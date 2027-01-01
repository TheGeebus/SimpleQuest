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
	FOnWorldStateFactAdded Delegate;
	Delegate.BindUFunction(Dynamic.Get(), GET_FUNCTION_NAME_CHECKED(UFactCatchUpTestListener, HandleObservedFact));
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

// -------------------------------------------------------------------------------------------------
// Clearing every fact is one change. A subscriber told that one fact is gone must not find the others
// still there, and the events go out in tag order, so the same game tells them the same way every run.
// -------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWorldStateChanges_ClearAllFactsIsOneChange,
	"SimpleCore.WorldState.Changes.ClearAllFactsIsOneChange", CatchUpTestFlags)
bool FWorldStateChanges_ClearAllFactsIsOneChange::RunTest(const FString& Parameters)
{
	FLiveCatchUpFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;

	// Added out of tag order, and one of them twice.
	Fixture.WorldState->AddFact(TAG_CatchUpFixture_Unrelated);
	Fixture.WorldState->AddFact(TAG_CatchUpFixture_Deep);
	Fixture.WorldState->AddFact(TAG_CatchUpFixture_Alpha);
	Fixture.WorldState->AddFact(TAG_CatchUpFixture_Alpha);

	Fixture.WorldState->SubscribeToFactRemoved(TAG_CatchUpFixture_Root, Fixture.Listener.Get(), &UFactCatchUpTestListener::HandleFactRemoved);
	int32 FactsLeftWhileTold = 0;
	Fixture.Listener->OnToldRemoved = [&Fixture, &FactsLeftWhileTold](const FGameplayTag)
	{
		FactsLeftWhileTold += Fixture.WorldState->GetAllFacts().Num();
	};
	int32 Refreshes = 0;
	const FDelegateHandle Refresh = Fixture.WorldState->OnAnyFactChanged.AddLambda([&Refreshes]() { ++Refreshes; });

	Fixture.WorldState->ClearAllFacts();
	const TArray<FGameplayTag> InTagOrder = { TAG_CatchUpFixture_Alpha, TAG_CatchUpFixture_Deep };
	TestTrue(TEXT("removals told in tag order, for the facts under the subscribed tag"), Fixture.Listener->ToldRemoved == InTagOrder);
	TestEqual(TEXT("facts still in the store while a subscriber was being told"), FactsLeftWhileTold, 0);
	TestEqual(TEXT("facts in the store afterward"), Fixture.WorldState->GetAllFacts().Num(), 0);
	TestEqual(TEXT("refreshes"), Refreshes, 1);

	Fixture.WorldState->AddFact(TAG_CatchUpFixture_Alpha);
	Fixture.WorldState->ClearAllFacts(true);
	TestEqual(TEXT("removals told once a suppressed clear had run as well"), Fixture.Listener->ToldRemoved.Num(), 2);
	TestFalse(TEXT("the fact is true after a suppressed clear"), Fixture.WorldState->HasFact(TAG_CatchUpFixture_Alpha));
	TestEqual(TEXT("refreshes after one more add and the suppressed clear"), Refreshes, 3);

	Fixture.WorldState->OnAnyFactChanged.Remove(Refresh);
	return true;
}

// -------------------------------------------------------------------------------------------------
// A map handed to RestoreFacts can be built by hand, so it can carry entries that are not facts: no tag,
// or a count below one. They are left out. Kept, one would be listed with the facts and announced as
// removed without ever having been true, and a negative count would swallow the adds that follow it.
// -------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWorldStateChanges_RestoreKeepsOnlyFacts,
	"SimpleCore.WorldState.Changes.RestoreKeepsOnlyFacts", CatchUpTestFlags)
bool FWorldStateChanges_RestoreKeepsOnlyFacts::RunTest(const FString& Parameters)
{
	FLiveCatchUpFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;
	Fixture.WorldState->SubscribeToFactRemoved(TAG_CatchUpFixture_Root, Fixture.Listener.Get(), &UFactCatchUpTestListener::HandleFactRemoved);

	TMap<FGameplayTag, int32> Saved;
	Saved.Add(TAG_CatchUpFixture_Alpha, 2);
	Saved.Add(TAG_CatchUpFixture_Deep, 0);
	Saved.Add(TAG_CatchUpFixture_Bravo, -1);
	Saved.Add(FGameplayTag(), 3);

	AddExpectedMessagePlain(TEXT("WorldState::RestoreFacts: left out 3 of 4"), ELogVerbosity::Warning);
	Fixture.WorldState->RestoreFacts(Saved);
	TestEqual(TEXT("entries in the store after restoring one fact and three entries that are not facts"),
		Fixture.WorldState->GetAllFacts().Num(), 1);
	TestEqual(TEXT("count of the fact that was restored"), Fixture.WorldState->GetFactValue(TAG_CatchUpFixture_Alpha), 2);

	Fixture.WorldState->ClearFact(TAG_CatchUpFixture_Deep);
	TestEqual(TEXT("removal events for a tag restored with a count of zero"), Fixture.Listener->ToldRemoved.Num(), 0);

	Fixture.WorldState->AddFact(TAG_CatchUpFixture_Bravo);
	TestTrue(TEXT("a fact added once is true, where the restored map had a count of -1 for it"),
		Fixture.WorldState->HasFact(TAG_CatchUpFixture_Bravo));
	return true;
}

// -------------------------------------------------------------------------------------------------
// The Blueprint nodes, called the way a graph calls them: a static function handed the object the
// graph belongs to.
// -------------------------------------------------------------------------------------------------
namespace
{
	/** Stands in for a graph's self: an object that belongs to the fixture's running game. */
	TStrongObjectPtr<UFactCatchUpTestListener> MakeGraphOwner(const FLiveCatchUpFixture& Fixture)
	{
		return TStrongObjectPtr<UFactCatchUpTestListener>(NewObject<UFactCatchUpTestListener>(Fixture.GameInstance.Get()));
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSimpleCoreNodes_FactsSurviveASaveAndLoad,
	"SimpleCore.BlueprintNodes.FactsSurviveASaveAndLoad", CatchUpTestFlags)
bool FSimpleCoreNodes_FactsSurviveASaveAndLoad::RunTest(const FString& Parameters)
{
	FLiveCatchUpFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;
	const TStrongObjectPtr<UFactCatchUpTestListener> Graph = MakeGraphOwner(Fixture);

	USimpleCoreBlueprintLibrary::AddFact(Graph.Get(), TAG_CatchUpFixture_Alpha);
	USimpleCoreBlueprintLibrary::AddFact(Graph.Get(), TAG_CatchUpFixture_Alpha);
	USimpleCoreBlueprintLibrary::AddFact(Graph.Get(), TAG_CatchUpFixture_Deep);

	const TMap<FGameplayTag, int32> Saved = USimpleCoreBlueprintLibrary::GetAllFacts(Graph.Get());
	USimpleCoreBlueprintLibrary::ClearAllFacts(Graph.Get());
	TestEqual(TEXT("facts in the store after Clear All Facts"), Fixture.WorldState->GetAllFacts().Num(), 0);
	TestEqual(TEXT("facts in the saved copy after the store was cleared"), Saved.Num(), 2);

	USimpleCoreBlueprintLibrary::RestoreFacts(Graph.Get(), Saved);
	TestEqual(TEXT("count of the fact added twice, after Restore Facts"),
		USimpleCoreBlueprintLibrary::GetFactValue(Graph.Get(), TAG_CatchUpFixture_Alpha), 2);
	TestTrue(TEXT("the fact added once is true after Restore Facts"), USimpleCoreBlueprintLibrary::HasFact(Graph.Get(), TAG_CatchUpFixture_Deep));

	// Restoring tells nobody. Whoever subscribes afterward is caught up on what came back.
	Fixture.Watch(TAG_CatchUpFixture_Root);
	TestEqual(TEXT("restored facts a new subscriber was caught up on"), Fixture.Listener->CatchUps, 2);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSimpleCoreNodes_FactEventsCarryTheTagAndCatchUp,
	"SimpleCore.BlueprintNodes.FactEventsCarryTheTagAndCatchUp", CatchUpTestFlags)
bool FSimpleCoreNodes_FactEventsCarryTheTagAndCatchUp::RunTest(const FString& Parameters)
{
	FLiveCatchUpFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;
	const TStrongObjectPtr<UFactCatchUpTestListener> Graph = MakeGraphOwner(Fixture);

	FOnWorldStateFactAdded OnAdded;
	OnAdded.BindUFunction(Graph.Get(), GET_FUNCTION_NAME_CHECKED(UFactCatchUpTestListener, HandleObservedFact));
	FOnWorldStateFactRemoved OnRemoved;
	OnRemoved.BindUFunction(Graph.Get(), GET_FUNCTION_NAME_CHECKED(UFactCatchUpTestListener, HandleObservedFactRemoved));

	Fixture.WorldState->AddFact(TAG_CatchUpFixture_Alpha);
	USimpleCoreBlueprintLibrary::SubscribeToFactAdded(Graph.Get(), TAG_CatchUpFixture_Root, OnAdded);
	USimpleCoreBlueprintLibrary::SubscribeToFactRemoved(Graph.Get(), TAG_CatchUpFixture_Root, OnRemoved);
	TestEqual(TEXT("times told about the fact that was already true"), Graph->TimesTold(TAG_CatchUpFixture_Alpha), 1);
	TestEqual(TEXT("events with Catch Up set, after subscribing"), Graph->CatchUps, 1);

	Fixture.WorldState->AddFact(TAG_CatchUpFixture_Deep);
	TestEqual(TEXT("times told about a fact added afterward"), Graph->TimesTold(TAG_CatchUpFixture_Deep), 1);
	TestEqual(TEXT("events with Catch Up set, after a live add"), Graph->CatchUps, 1);
	TestEqual(TEXT("removal events while facts were only being added"), Graph->ToldRemoved.Num(), 0);

	Fixture.WorldState->RemoveFact(TAG_CatchUpFixture_Alpha);
	const TArray<FGameplayTag> OneRemoval = { TAG_CatchUpFixture_Alpha };
	TestTrue(TEXT("one removal event, carrying the removed fact's tag"), Graph->ToldRemoved == OneRemoval);
	TestEqual(TEXT("added events after a removal"), Graph->Told.Num(), 2);

	// Some other message on a watched tag is not a fact changing.
	Fixture.Signals->PublishMessage(TAG_CatchUpFixture_Deep, FSignalDedupeTestEvent());
	TestEqual(TEXT("added events after another kind of message on a watched tag"), Graph->Told.Num(), 2);
	TestEqual(TEXT("removal events after another kind of message on a watched tag"), Graph->ToldRemoved.Num(), 1);

	USimpleCoreBlueprintLibrary::UnsubscribeListener(Graph.Get());
	Fixture.WorldState->AddFact(TAG_CatchUpFixture_Bravo);
	Fixture.WorldState->RemoveFact(TAG_CatchUpFixture_Deep);
	TestEqual(TEXT("added events after Unsubscribe Listener"), Graph->Told.Num(), 2);
	TestEqual(TEXT("removal events after Unsubscribe Listener"), Graph->ToldRemoved.Num(), 1);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSimpleCoreNodes_ReadinessHolds,
	"SimpleCore.BlueprintNodes.ReadinessHolds", CatchUpTestFlags)
bool FSimpleCoreNodes_ReadinessHolds::RunTest(const FString& Parameters)
{
	FLiveCatchUpFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;
	const TStrongObjectPtr<UFactCatchUpTestListener> Graph = MakeGraphOwner(Fixture);

	const FName Hold(TEXT("ReadinessNodeTestHold"));
	TestTrue(TEXT("Is State Ready, before any hold"), USimpleCoreBlueprintLibrary::IsStateReady(Graph.Get()));
	USimpleCoreBlueprintLibrary::AddReadinessHold(Graph.Get(), Hold);
	TestFalse(TEXT("Is State Ready, while a hold is in place"), USimpleCoreBlueprintLibrary::IsStateReady(Graph.Get()));
	USimpleCoreBlueprintLibrary::ReleaseReadinessHold(Graph.Get(), Hold);
	TestTrue(TEXT("Is State Ready, once the hold is released"), USimpleCoreBlueprintLibrary::IsStateReady(Graph.Get()));
	return true;
}

// -------------------------------------------------------------------------------------------------
// An event bound with Subscribe To Fact Added or Subscribe To Fact Removed while a readiness hold is in
// place hears nothing until the last hold is released: the store is still being filled, so what changes
// meanwhile hasn't just happened. On release it is caught up on the whole store, once for each fact.
// -------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSimpleCoreNodes_FactEventsWaitForAHold,
	"SimpleCore.BlueprintNodes.FactEventsWaitForAHold", CatchUpTestFlags)
bool FSimpleCoreNodes_FactEventsWaitForAHold::RunTest(const FString& Parameters)
{
	FLiveCatchUpFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;
	const TStrongObjectPtr<UFactCatchUpTestListener> Graph = MakeGraphOwner(Fixture);
	const TStrongObjectPtr<UFactCatchUpTestListener> Leaver = MakeGraphOwner(Fixture);

	FOnWorldStateFactAdded OnAdded;
	OnAdded.BindUFunction(Graph.Get(), GET_FUNCTION_NAME_CHECKED(UFactCatchUpTestListener, HandleObservedFact));
	FOnWorldStateFactRemoved OnRemoved;
	OnRemoved.BindUFunction(Graph.Get(), GET_FUNCTION_NAME_CHECKED(UFactCatchUpTestListener, HandleObservedFactRemoved));
	FOnWorldStateFactAdded LeaverOnAdded;
	LeaverOnAdded.BindUFunction(Leaver.Get(), GET_FUNCTION_NAME_CHECKED(UFactCatchUpTestListener, HandleObservedFact));

	// One fact is true before the hold. The loading below removes it.
	Fixture.WorldState->AddFact(TAG_CatchUpFixture_Alpha);
	const FName Hold(TEXT("FactEventHoldTest"));
	USimpleCoreBlueprintLibrary::AddReadinessHold(Graph.Get(), Hold);

	// One event subscribed to a tag and to a tag beneath it, so the release has a fact it could tell twice.
	USimpleCoreBlueprintLibrary::SubscribeToFactAdded(Graph.Get(), TAG_CatchUpFixture_Root, OnAdded);
	USimpleCoreBlueprintLibrary::SubscribeToFactAdded(Graph.Get(), TAG_CatchUpFixture_Bravo, OnAdded);
	USimpleCoreBlueprintLibrary::SubscribeToFactRemoved(Graph.Get(), TAG_CatchUpFixture_Root, OnRemoved);
	USimpleCoreBlueprintLibrary::SubscribeToFactAdded(Leaver.Get(), TAG_CatchUpFixture_Root, LeaverOnAdded);
	TestEqual(TEXT("added events as an event subscribes during a hold"), Graph->Told.Num(), 0);

	// The store is filled three ways: a fact added, a fact removed, and a map restored.
	Graph->Told.Reset();
	Fixture.WorldState->AddFact(TAG_CatchUpFixture_Deep);
	Fixture.WorldState->RemoveFact(TAG_CatchUpFixture_Alpha);
	TMap<FGameplayTag, int32> Loaded = Fixture.WorldState->GetAllFacts();
	Loaded.Add(TAG_CatchUpFixture_Bravo, 1);
	Fixture.WorldState->RestoreFacts(Loaded);
	TestEqual(TEXT("added events while the store is filled during the hold"), Graph->Told.Num(), 0);
	TestEqual(TEXT("removal events while the store is filled during the hold"), Graph->ToldRemoved.Num(), 0);

	Graph->Told.Reset();
	Graph->ToldRemoved.Reset();
	Graph->CatchUps = 0;
	Leaver->Told.Reset();
	USimpleCoreBlueprintLibrary::UnsubscribeListener(Leaver.Get());
	USimpleCoreBlueprintLibrary::ReleaseReadinessHold(Graph.Get(), Hold);
	const TArray<FGameplayTag> InTagOrder = { TAG_CatchUpFixture_Bravo, TAG_CatchUpFixture_Deep };
	TestTrue(TEXT("facts told as the hold is released: each one once, in tag order"), Graph->Told == InTagOrder);
	TestEqual(TEXT("events with Catch Up set, as the hold is released"), Graph->CatchUps, 2);
	TestEqual(TEXT("removal events as the hold is released"), Graph->ToldRemoved.Num(), 0);
	TestEqual(TEXT("added events for an event that unsubscribed while it waited"), Leaver->Told.Num(), 0);

	// From here on it is an ordinary subscription.
	Graph->Told.Reset();
	Graph->CatchUps = 0;
	Fixture.WorldState->AddFact(TAG_CatchUpFixture_Alpha);
	TestEqual(TEXT("added events for one fact added after the release"), Graph->Told.Num(), 1);
	TestEqual(TEXT("events with Catch Up set, for one fact added after the release"), Graph->CatchUps, 0);
	Fixture.WorldState->RemoveFact(TAG_CatchUpFixture_Alpha);
	TestEqual(TEXT("removal events for one fact removed after the release"), Graph->ToldRemoved.Num(), 1);
	return true;
}

// -------------------------------------------------------------------------------------------------
// Two delegates for a tool that writes down what the store and the bus did, in the order they did it:
// OnFactWritten hears every write as it is made, and OnMessagePublished hears every publish before
// its subscribers do.
// -------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWorldStateTaps_EveryWriteIsReportedAsItIsMade,
	"SimpleCore.WorldState.Taps.EveryWriteIsReportedAsItIsMade", CatchUpTestFlags)
bool FWorldStateTaps_EveryWriteIsReportedAsItIsMade::RunTest(const FString& Parameters)
{
	// One list of everything heard, in the order it was heard: each write, each event the store published, and OnAnyFactChanged.
	// Declared ahead of the fixture so that it outlives the store and the bus it listens to.
	TArray<FString> Heard;

	FLiveCatchUpFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;
	UWorldStateSubsystem* WorldState = Fixture.WorldState;

	const auto Leaf = [](const FGameplayTag& Tag)
	{
		FString Parents, Name;
		return Tag.ToString().Split(TEXT("."), &Parents, &Name, ESearchCase::CaseSensitive, ESearchDir::FromEnd) ? Name : Tag.ToString();
	};
	WorldState->OnFactWritten.AddLambda([&Heard, Leaf](const FGameplayTag Tag, const int32 NewCount, const bool bPublishes)
	{
		Heard.Add(FString::Printf(TEXT("write %s=%d%s"), *Leaf(Tag), NewCount, bPublishes ? TEXT(" published") : TEXT("")));
	});
	WorldState->OnAnyFactChanged.AddLambda([&Heard] { Heard.Add(TEXT("changed")); });
	Fixture.Signals->OnMessagePublished.AddLambda([&Heard, Leaf](TConstArrayView<FGameplayTag>, const FInstancedStruct& Payload, bool)
	{
		const FWorldStateFactAddedEvent* Added = Payload.GetPtr<FWorldStateFactAddedEvent>();
		const FWorldStateFactRemovedEvent* Removed = Payload.GetPtr<FWorldStateFactRemovedEvent>();
		if (Added) { Heard.Add(TEXT("added ") + Leaf(Added->StateTag)); }
		if (Removed) { Heard.Add(TEXT("removed ") + Leaf(Removed->StateTag)); }
	});

	// Everything heard since the last call, as one line, so a failure shows the whole order.
	const auto Take = [&Heard]
	{
		const FString Line = FString::Join(Heard, TEXT(", "));
		Heard.Reset();
		return Line;
	};

	// Outside a scope: the write, then the event it causes if there is one, then OnAnyFactChanged.
	WorldState->AddFact(TAG_CatchUpFixture_Alpha);
	TestEqual(TEXT("heard for a first add"), Take(), FString(TEXT("write Alpha=1 published, added Alpha, changed")));
	WorldState->AddFact(TAG_CatchUpFixture_Alpha);
	TestEqual(TEXT("heard for a second add, which publishes nothing"), Take(), FString(TEXT("write Alpha=2, changed")));
	WorldState->RemoveFact(TAG_CatchUpFixture_Alpha);
	TestEqual(TEXT("heard for a remove that leaves the fact true"), Take(), FString(TEXT("write Alpha=1, changed")));
	WorldState->RemoveFact(TAG_CatchUpFixture_Alpha);
	TestEqual(TEXT("heard for the remove that ends the fact"), Take(), FString(TEXT("write Alpha=0 published, removed Alpha, changed")));
	WorldState->RemoveFact(TAG_CatchUpFixture_Alpha);
	WorldState->ClearFact(TAG_CatchUpFixture_Alpha);
	TestEqual(TEXT("heard for a remove and a clear of a fact that isn't there"), Take(), FString());

	// The broadcast mode decides whether the write says it publishes.
	WorldState->AddFact(TAG_CatchUpFixture_Bravo, EFactBroadcastMode::Suppress);
	TestEqual(TEXT("heard for a first add with Suppress"), Take(), FString(TEXT("write Bravo=1, changed")));
	WorldState->AddFact(TAG_CatchUpFixture_Bravo, EFactBroadcastMode::Always);
	TestEqual(TEXT("heard for a second add with Always"), Take(), FString(TEXT("write Bravo=2 published, added Bravo, changed")));
	WorldState->ClearFact(TAG_CatchUpFixture_Bravo);
	TestEqual(TEXT("heard for a clear of a fact counted twice"), Take(), FString(TEXT("write Bravo=0 published, removed Bravo, changed")));
	WorldState->AddFact(TAG_CatchUpFixture_Bravo);
	Take();
	WorldState->ClearFact(TAG_CatchUpFixture_Bravo, /*bSuppressBroadcast*/ true);
	TestEqual(TEXT("heard for a clear with its event suppressed"), Take(), FString(TEXT("write Bravo=0, changed")));

	// Inside a scope each write is heard as it is made, ahead of every event, and the events wait for the scope to end.
	{
		const FScopedFactChanges Together(WorldState);
		WorldState->AddFact(TAG_CatchUpFixture_Alpha);
		WorldState->AddFact(TAG_CatchUpFixture_Deep, EFactBroadcastMode::Suppress);
		WorldState->RemoveFact(TAG_CatchUpFixture_Alpha);
		TestEqual(TEXT("heard inside a scope, before it ends"), Take(),
			FString(TEXT("write Alpha=1 published, write Deep=1, write Alpha=0 published")));
	}
	TestEqual(TEXT("heard as the scope ends"), Take(), FString(TEXT("added Alpha, removed Alpha, changed")));

	// Clear All Facts is one scope: every write, then every event.
	WorldState->AddFact(TAG_CatchUpFixture_Alpha);
	Take();
	WorldState->ClearAllFacts();
	TestEqual(TEXT("heard for Clear All Facts with two facts in the store"), Take(),
		FString(TEXT("write Alpha=0 published, write Deep=0 published, removed Alpha, removed Deep, changed")));

	// Restore Facts replaces the store in one step, publishes nothing, and reports each count it changed, in tag order.
	WorldState->AddFact(TAG_CatchUpFixture_Alpha);
	WorldState->AddFact(TAG_CatchUpFixture_Alpha);
	WorldState->AddFact(TAG_CatchUpFixture_Bravo);
	WorldState->AddFact(TAG_CatchUpFixture_Unrelated);
	Take();
	TMap<FGameplayTag, int32> Loaded;
	Loaded.Add(TAG_CatchUpFixture_Deep, 3);
	Loaded.Add(TAG_CatchUpFixture_Bravo, 1);
	Loaded.Add(TAG_CatchUpFixture_Alpha, 1);
	WorldState->RestoreFacts(Loaded);
	TestEqual(TEXT("heard for a restore that lowers one count, leaves one alone, adds a fact, and drops one"), Take(),
		FString(TEXT("write Alpha=1, write Deep=3, write CatchUpFixtureOther=0, changed")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSignalTaps_EveryPublishIsReportedBeforeItsSubscribers,
	"SimpleCore.Signal.Taps.EveryPublishIsReportedBeforeItsSubscribers", CatchUpTestFlags)
bool FSignalTaps_EveryPublishIsReportedBeforeItsSubscribers::RunTest(const FString& Parameters)
{
	// What one call to OnMessagePublished said, and how many times the subscriber had been called by then.
	struct FReport
	{
		TArray<FGameplayTag> Channels;
		FInstancedStruct Payload;
		bool bAllChannels = false;
		int32 CallsByThen = 0;
	};

	// Both declared ahead of the fixture, so that they outlive the bus that reports to them.
	TArray<FReport> Reports;
	const TStrongObjectPtr<USignalDedupeTestListener> Subscriber(NewObject<USignalDedupeTestListener>());

	FLiveCatchUpFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;
	USignalSubsystem* Signals = Fixture.Signals;

	// One handler, subscribed to the root and to a tag beneath it. A publish that removes repeats calls it once.
	Signals->SubscribeMessage<FSignalDedupeTestEvent>(TAG_CatchUpFixture_Root, Subscriber.Get(), &USignalDedupeTestListener::HandlerA);
	Signals->SubscribeMessage<FSignalDedupeTestEvent>(TAG_CatchUpFixture_Alpha, Subscriber.Get(), &USignalDedupeTestListener::HandlerA);
	Signals->OnMessagePublished.AddLambda([&Reports, &Subscriber](const TConstArrayView<FGameplayTag> Channels, const FInstancedStruct& Payload,
		const bool bAllChannels)
	{
		FReport& Report = Reports.AddDefaulted_GetRef();
		Report.Channels = Channels;
		Report.Payload = Payload;
		Report.bAllChannels = bAllChannels;
		Report.CallsByThen = Subscriber->CallsA;
	});

	// Each event carries its own number, so a report can be matched to the publish it is for.
	const auto Event = [](const int32 Value)
	{
		FSignalDedupeTestEvent Numbered;
		Numbered.Value = Value;
		return Numbered;
	};
	const auto NumberOf = [](const FReport& Report)
	{
		const FSignalDedupeTestEvent* Numbered = Report.Payload.GetPtr<FSignalDedupeTestEvent>();
		return Numbered ? Numbered->Value : -1;
	};

	// The three ways to publish, what each is reported as, and how many times it calls the subscriber.
	struct FWay
	{
		const TCHAR* Name;
		TFunction<void()> Publish;
		TArray<FGameplayTag> ChannelsReported;
		bool bAllChannelsReported;
		int32 Calls;
	};
	const TArray<FGameplayTag> Untidy = { TAG_CatchUpFixture_Alpha, FGameplayTag(), TAG_CatchUpFixture_Deep, TAG_CatchUpFixture_Alpha };
	const TArray<FGameplayTag> Tidy = { TAG_CatchUpFixture_Alpha, TAG_CatchUpFixture_Deep };
	const TArray<FWay> Ways = {
		{ TEXT("a publish on one channel"), [&] { Signals->PublishMessage(TAG_CatchUpFixture_Alpha, Event(1)); },
			{ TAG_CatchUpFixture_Alpha }, false, 1 },
		{ TEXT("a publish on several channels"), [&] { Signals->PublishMessageOnChannels(Untidy, Event(2)); }, Tidy, false, 1 },
		{ TEXT("a publish on all of several channels"), [&] { Signals->PublishMessageOnChannels(Untidy, Event(3), true); }, Tidy, true, 3 },
	};
	for (const FWay& Way : Ways)
	{
		Reports.Reset();
		Subscriber->CallsA = 0;
		Way.Publish();
		if (!TestEqual(*FString::Printf(TEXT("reports for %s"), Way.Name), Reports.Num(), 1)) return false;
		const FReport Report = Reports[0];
		TestTrue(*FString::Printf(TEXT("channels reported for %s: each valid one once, in the order given"), Way.Name),
			Report.Channels == Way.ChannelsReported);
		TestEqual(*FString::Printf(TEXT("all channels, as reported for %s"), Way.Name), Report.bAllChannels, Way.bAllChannelsReported);
		TestEqual(*FString::Printf(TEXT("subscriber calls made before the report for %s"), Way.Name), Report.CallsByThen, 0);
		TestEqual(*FString::Printf(TEXT("subscriber calls made by %s"), Way.Name), Subscriber->CallsA, Way.Calls);

		// Published again from the report alone, it reaches the subscriber the same way.
		const FGameplayTag ChannelGiven = Subscriber->LastChannelA;
		Subscriber->CallsA = 0;
		Subscriber->LastChannelA = FGameplayTag();
		Signals->PublishMessageOnChannelsRaw(Report.Channels, Report.Payload, Report.bAllChannels);
		TestEqual(*FString::Printf(TEXT("subscriber calls when %s is published again from its report"), Way.Name), Subscriber->CallsA, Way.Calls);
		TestTrue(*FString::Printf(TEXT("the channel the subscriber is given when %s is published again from its report"), Way.Name),
			Subscriber->LastChannelA == ChannelGiven);
	}

	// A publish nobody hears is still reported. One with no valid channel is not.
	Reports.Reset();
	Signals->PublishMessage(TAG_CatchUpFixture_Unrelated, Event(4));
	Signals->PublishRawMessage(FGameplayTag(), FInstancedStruct::Make(Event(5)));
	Signals->PublishMessageOnChannels(TArray<FGameplayTag>{ FGameplayTag() }, Event(6));
	TestEqual(TEXT("reports for one publish nobody hears and two with no valid channel"), Reports.Num(), 1);
	TestEqual(TEXT("the number of the event that was reported"), Reports.Num() > 0 ? NumberOf(Reports[0]) : -1, 4);

	// A publish made by a subscriber is reported when it is made, partway through the publish that called the subscriber.
	Reports.Reset();
	Subscriber->CallsA = 0;
	Subscriber->OnA = [Signals, &Event] { Signals->PublishMessage(TAG_CatchUpFixture_Unrelated, Event(8)); };
	Signals->PublishMessage(TAG_CatchUpFixture_Deep, Event(7));
	Subscriber->OnA = nullptr;
	if (!TestEqual(TEXT("reports for a publish whose subscriber publishes"), Reports.Num(), 2)) return false;
	TestTrue(TEXT("the outer publish is reported first, then the one its subscriber made"), NumberOf(Reports[0]) == 7 && NumberOf(Reports[1]) == 8);
	TestEqual(TEXT("subscriber calls made before the inner publish was reported"), Reports[1].CallsByThen, 1);
	return true;
}

// -------------------------------------------------------------------------------------------------
// A node called from something that isn't part of a running game has nothing to act on, and says so by
// name. Two callers are left quiet on purpose: the unsubscribe nodes, which run during teardown, and
// anything in an editor world, where a Construction Script can run every frame.
// -------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSimpleCoreNodes_SayWhenThereIsNoGame,
	"SimpleCore.BlueprintNodes.SayWhenThereIsNoGame", CatchUpTestFlags)
bool FSimpleCoreNodes_SayWhenThereIsNoGame::RunTest(const FString& Parameters)
{
	const FCatchUpFixtureTags Tags;
	const UWorld::InitializationValues Bare = UWorld::InitializationValues().InitializeScenes(false).CreatePhysicsScene(false).CreateFXSystem(false)
		.AllowAudioPlayback(false).CreateNavigation(false).CreateAISystem(false).ShouldSimulatePhysics(false).RequiresHitProxies(false);

	// In no world at all.
	const TStrongObjectPtr<UFactCatchUpTestListener> Stray(NewObject<UFactCatchUpTestListener>());
	AddExpectedMessagePlain(TEXT("Add Fact was called from"), ELogVerbosity::Warning);
	USimpleCoreBlueprintLibrary::AddFact(Stray.Get(), TAG_CatchUpFixture_Alpha);

	const int32 WarningsBeforeUnsubscribing = ExecutionInfo.GetWarningTotal();
	USimpleCoreBlueprintLibrary::UnsubscribeListener(Stray.Get());
	USimpleCoreBlueprintLibrary::UnsubscribeFromChannel(TAG_CatchUpFixture_Alpha, Stray.Get());
	TestEqual(TEXT("Warnings from the two unsubscribe nodes"), ExecutionInfo.GetWarningTotal() - WarningsBeforeUnsubscribing, 0);

	// In a game whose game instance has no subsystems yet, as during its Init event.
	UWorld* GameWorld = UWorld::CreateWorld(EWorldType::Game, false, NAME_None, nullptr, true, ERHIFeatureLevel::Num, &Bare);
	GameWorld->SetGameInstance(NewObject<UGameInstance>(GEngine));
	AddExpectedMessagePlain(TEXT("Restore Facts was called while the game instance"), ELogVerbosity::Warning);
	USimpleCoreBlueprintLibrary::RestoreFacts(NewObject<UFactCatchUpTestListener>(GameWorld), TMap<FGameplayTag, int32>());
	GameWorld->SetGameInstance(nullptr);
	GameWorld->DestroyWorld(false);

	// In an editor world. A different node from the one above, whose Warning the test expects: an expected message isn't counted.
	UWorld* PreviewWorld = UWorld::CreateWorld(EWorldType::EditorPreview, false, NAME_None, nullptr, true, ERHIFeatureLevel::Num, &Bare);
	const int32 WarningsBeforeTheEditorWorld = ExecutionInfo.GetWarningTotal();
	USimpleCoreBlueprintLibrary::RemoveFact(NewObject<UFactCatchUpTestListener>(PreviewWorld), TAG_CatchUpFixture_Alpha);
	TestEqual(TEXT("Warnings from a node called in an editor world"), ExecutionInfo.GetWarningTotal() - WarningsBeforeTheEditorWorld, 0);
	PreviewWorld->DestroyWorld(false);
	return true;
}


// -------------------------------------------------------------------------------------------------
// The forms of SubscribeToFactAdded and SubscribeToFactRemoved that take a bound value. One object watches
// facts for many rows it keeps as data, subscribes once per row, and each delivery says which row it is for.
// A row is its own handler: it is caught up on its own, told once however many of its subscriptions match,
// and ended on its own.
// -------------------------------------------------------------------------------------------------
namespace
{
	using FRowFactAddedHandler = void(UFactCatchUpTestListener::*)(FGameplayTag, const FWorldStateFactAddedEvent&, int32);
	using FRowFactRemovedHandler = void(UFactCatchUpTestListener::*)(FGameplayTag, const FWorldStateFactRemovedEvent&, int32);

	/** Subscribes the fixture's listener to a fact becoming true, for one row. */
	FDelegateHandle WatchRow(const FLiveCatchUpFixture& Fixture, const FGameplayTag Tag, const int32 Row,
		const ESignalRoutingMode Routing = FSignalRoutingDefaults::HierarchicalSubscribe, FDelegateHandle* OutHandle = nullptr)
	{
		UFactCatchUpTestListener* Listener = Fixture.Listener.Get();
		return Fixture.WorldState->SubscribeToFactAdded(Tag, Listener, &UFactCatchUpTestListener::HandleRowFact, Row, Routing, OutHandle);
	}

	/** Subscribes the fixture's listener to a fact becoming false, for one row. */
	FDelegateHandle WatchRowRemoved(const FLiveCatchUpFixture& Fixture, const FGameplayTag Tag, const int32 Row,
		const ESignalRoutingMode Routing = FSignalRoutingDefaults::HierarchicalSubscribe)
	{
		UFactCatchUpTestListener* Listener = Fixture.Listener.Get();
		return Fixture.WorldState->SubscribeToFactRemoved(Tag, Listener, &UFactCatchUpTestListener::HandleRowFactRemoved, Row, Routing);
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWorldStateBoundValue_EachRowIsCaughtUpOnAFactThatIsAlreadyTrue,
	"SimpleCore.WorldState.BoundValue.EachRowIsCaughtUpOnAFactThatIsAlreadyTrue", CatchUpTestFlags)
bool FWorldStateBoundValue_EachRowIsCaughtUpOnAFactThatIsAlreadyTrue::RunTest(const FString& Parameters)
{
	FLiveCatchUpFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;

	// Both rows through one function on one object, which without a bound value would be one handler, told once.
	Fixture.WorldState->AddFact(TAG_CatchUpFixture_Alpha);
	WatchRow(Fixture, TAG_CatchUpFixture_Root, 1);
	WatchRow(Fixture, TAG_CatchUpFixture_Root, 2);

	TestEqual(TEXT("times the first row was told of the fact"), Fixture.Listener->TimesRowTold(1, TAG_CatchUpFixture_Alpha), 1);
	TestEqual(TEXT("times the second row was told of the fact"), Fixture.Listener->TimesRowTold(2, TAG_CatchUpFixture_Alpha), 1);
	TestEqual(TEXT("calls in all"), Fixture.Listener->RowsTold.Num(), 2);
	TestEqual(TEXT("calls flagged as a catch-up"), Fixture.Listener->RowCatchUps, 2);
	for (const FGameplayTag& Handed : Fixture.Listener->RowChannels)
	{
		TestTrue(TEXT("the tag the handler is handed is the fact's own"), Handed == TAG_CatchUpFixture_Alpha);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWorldStateBoundValue_OverlappingSubscriptionsForOneRowCatchUpOnce,
	"SimpleCore.WorldState.BoundValue.OverlappingSubscriptionsForOneRowCatchUpOnce", CatchUpTestFlags)
bool FWorldStateBoundValue_OverlappingSubscriptionsForOneRowCatchUpOnce::RunTest(const FString& Parameters)
{
	FLiveCatchUpFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;

	Fixture.WorldState->AddFact(TAG_CatchUpFixture_Alpha);
	Fixture.WorldState->AddFact(TAG_CatchUpFixture_Deep);

	// Wide first, then narrow: the row's second subscription has nothing new to say.
	WatchRow(Fixture, TAG_CatchUpFixture_Root, 1);
	WatchRow(Fixture, TAG_CatchUpFixture_Bravo, 1);
	TestEqual(TEXT("wide then narrow: times told about the fact both match"), Fixture.Listener->TimesRowTold(1, TAG_CatchUpFixture_Deep), 1);
	TestEqual(TEXT("wide then narrow: times told about the fact one matches"), Fixture.Listener->TimesRowTold(1, TAG_CatchUpFixture_Alpha), 1);

	// Narrow first, then wide: the second still has to bring the fact the first couldn't match.
	WatchRow(Fixture, TAG_CatchUpFixture_Bravo, 2);
	WatchRow(Fixture, TAG_CatchUpFixture_Root, 2);
	TestEqual(TEXT("narrow then wide: times told about the fact both match"), Fixture.Listener->TimesRowTold(2, TAG_CatchUpFixture_Deep), 1);
	TestEqual(TEXT("narrow then wide: times told about the fact one matches"), Fixture.Listener->TimesRowTold(2, TAG_CatchUpFixture_Alpha), 1);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWorldStateBoundValue_EachRowIsToldOnceWhenAFactBecomesTrue,
	"SimpleCore.WorldState.BoundValue.EachRowIsToldOnceWhenAFactBecomesTrue", CatchUpTestFlags)
bool FWorldStateBoundValue_EachRowIsToldOnceWhenAFactBecomesTrue::RunTest(const FString& Parameters)
{
	FLiveCatchUpFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;

	WatchRow(Fixture, TAG_CatchUpFixture_Root, 1);
	WatchRow(Fixture, TAG_CatchUpFixture_Bravo, 1);   // the first row again, on a tag nearer the fact
	WatchRow(Fixture, TAG_CatchUpFixture_Root, 2);
	Fixture.WorldState->AddFact(TAG_CatchUpFixture_Deep);

	TestEqual(TEXT("times the row with two subscriptions was told"), Fixture.Listener->TimesRowTold(1, TAG_CatchUpFixture_Deep), 1);
	TestEqual(TEXT("times the row with one subscription was told"), Fixture.Listener->TimesRowTold(2, TAG_CatchUpFixture_Deep), 1);
	TestEqual(TEXT("calls flagged as a catch-up"), Fixture.Listener->RowCatchUps, 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWorldStateBoundValue_AHandlerCanTakeItsValueByConstReference,
	"SimpleCore.WorldState.BoundValue.AHandlerCanTakeItsValueByConstReference", CatchUpTestFlags)
bool FWorldStateBoundValue_AHandlerCanTakeItsValueByConstReference::RunTest(const FString& Parameters)
{
	FLiveCatchUpFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;

	const FGuid First = FGuid::NewGuid();
	const FGuid Second = FGuid::NewGuid();
	Fixture.WorldState->AddFact(TAG_CatchUpFixture_Alpha);
	{
		// The value given lives only as long as this block, so what the handler is handed later is the subscription's own copy.
		const FGuid Given = First;
		Fixture.WorldState->SubscribeToFactAdded(TAG_CatchUpFixture_Root, Fixture.Listener.Get(), &UFactCatchUpTestListener::HandleGuidFact, Given);
	}
	Fixture.WorldState->SubscribeToFactAdded(TAG_CatchUpFixture_Root, Fixture.Listener.Get(), &UFactCatchUpTestListener::HandleGuidFact, Second);
	if (TestEqual(TEXT("catch-up calls"), Fixture.Listener->GuidsTold.Num(), 2))
	{
		TestTrue(TEXT("the first catch-up was handed the first value"), Fixture.Listener->GuidsTold[0] == First);
		TestTrue(TEXT("the second catch-up was handed the second value"), Fixture.Listener->GuidsTold[1] == Second);
	}

	Fixture.Listener->GuidsTold.Reset();
	Fixture.WorldState->AddFact(TAG_CatchUpFixture_Bravo);
	TestEqual(TEXT("live calls"), Fixture.Listener->GuidsTold.Num(), 2);
	TestTrue(TEXT("a live call was handed the first value"), Fixture.Listener->GuidsTold.Contains(First));
	TestTrue(TEXT("a live call was handed the second value"), Fixture.Listener->GuidsTold.Contains(Second));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWorldStateBoundValue_OneRowsHandleEndsOnlyThatRow,
	"SimpleCore.WorldState.BoundValue.OneRowsHandleEndsOnlyThatRow", CatchUpTestFlags)
bool FWorldStateBoundValue_OneRowsHandleEndsOnlyThatRow::RunTest(const FString& Parameters)
{
	FLiveCatchUpFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;

	const FDelegateHandle First = WatchRow(Fixture, TAG_CatchUpFixture_Root, 1);
	WatchRow(Fixture, TAG_CatchUpFixture_Root, 2);
	TestTrue(TEXT("subscribing a row returns a handle"), First.IsValid());

	Fixture.Signals->UnsubscribeMessage(TAG_CatchUpFixture_Root, First);
	Fixture.WorldState->AddFact(TAG_CatchUpFixture_Alpha);
	TestEqual(TEXT("times the row that was ended was told"), Fixture.Listener->TimesRowTold(1, TAG_CatchUpFixture_Alpha), 0);
	TestEqual(TEXT("times the other row was told"), Fixture.Listener->TimesRowTold(2, TAG_CatchUpFixture_Alpha), 1);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWorldStateBoundValue_ARowCanEndItsSubscriptionWhileItIsCaughtUp,
	"SimpleCore.WorldState.BoundValue.ARowCanEndItsSubscriptionWhileItIsCaughtUp", CatchUpTestFlags)
bool FWorldStateBoundValue_ARowCanEndItsSubscriptionWhileItIsCaughtUp::RunTest(const FString& Parameters)
{
	FLiveCatchUpFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;

	Fixture.WorldState->AddFact(TAG_CatchUpFixture_Alpha);
	Fixture.WorldState->AddFact(TAG_CatchUpFixture_Bravo);

	// The handle is needed inside the first delivery, before the call that returns it has returned.
	FDelegateHandle Mine;
	bool bHadTheHandleInTime = false;
	Fixture.Listener->OnRowTold = [&Fixture, &Mine, &bHadTheHandleInTime](const int32, const FGameplayTag)
	{
		bHadTheHandleInTime = Mine.IsValid();
		Fixture.Signals->UnsubscribeMessage(TAG_CatchUpFixture_Root, Mine);
	};
	const FDelegateHandle Returned = WatchRow(Fixture, TAG_CatchUpFixture_Root, 1, FSignalRoutingDefaults::HierarchicalSubscribe, &Mine);
	Fixture.WorldState->AddFact(TAG_CatchUpFixture_Deep);

	TestTrue(TEXT("the handle was set before the first delivery"), bHadTheHandleInTime);
	TestTrue(TEXT("the handle set is the one returned"), Returned == Mine);
	TestEqual(TEXT("calls, of two facts already true and one added after"), Fixture.Listener->RowsTold.Num(), 1);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWorldStateBoundValue_ARowWatchingExactlyOneTagHearsOnlyThatTag,
	"SimpleCore.WorldState.BoundValue.ARowWatchingExactlyOneTagHearsOnlyThatTag", CatchUpTestFlags)
bool FWorldStateBoundValue_ARowWatchingExactlyOneTagHearsOnlyThatTag::RunTest(const FString& Parameters)
{
	FLiveCatchUpFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;

	Fixture.WorldState->AddFact(TAG_CatchUpFixture_Alpha);
	WatchRow(Fixture, TAG_CatchUpFixture_Root, 1, ESignalRoutingMode::ExactMatch);
	TestEqual(TEXT("catch-up calls about a fact under the tag"), Fixture.Listener->RowsTold.Num(), 0);

	Fixture.WorldState->AddFact(TAG_CatchUpFixture_Deep);
	TestEqual(TEXT("live calls about a fact under the tag"), Fixture.Listener->RowsTold.Num(), 0);

	Fixture.WorldState->AddFact(TAG_CatchUpFixture_Root);
	TestEqual(TEXT("live calls about the tag itself"), Fixture.Listener->TimesRowTold(1, TAG_CatchUpFixture_Root), 1);

	WatchRowRemoved(Fixture, TAG_CatchUpFixture_Root, 1, ESignalRoutingMode::ExactMatch);
	Fixture.WorldState->RemoveFact(TAG_CatchUpFixture_Alpha);
	TestEqual(TEXT("calls about a fact under the tag becoming false"), Fixture.Listener->RowsToldRemoved.Num(), 0);
	Fixture.WorldState->RemoveFact(TAG_CatchUpFixture_Root);
	TestEqual(TEXT("calls about the tag itself becoming false"), Fixture.Listener->TimesRowToldRemoved(1, TAG_CatchUpFixture_Root), 1);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWorldStateBoundValue_EachRowIsToldOnceWhenAFactStopsBeingTrue,
	"SimpleCore.WorldState.BoundValue.EachRowIsToldOnceWhenAFactStopsBeingTrue", CatchUpTestFlags)
bool FWorldStateBoundValue_EachRowIsToldOnceWhenAFactStopsBeingTrue::RunTest(const FString& Parameters)
{
	FLiveCatchUpFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;

	Fixture.WorldState->AddFact(TAG_CatchUpFixture_Alpha);
	WatchRowRemoved(Fixture, TAG_CatchUpFixture_Root, 1);
	WatchRowRemoved(Fixture, TAG_CatchUpFixture_Alpha, 1);   // the first row again, on the fact's own tag
	const FDelegateHandle Second = WatchRowRemoved(Fixture, TAG_CatchUpFixture_Root, 2);
	TestTrue(TEXT("subscribing a row returns a handle"), Second.IsValid());
	Fixture.WorldState->RemoveFact(TAG_CatchUpFixture_Alpha);

	TestEqual(TEXT("times the row with two subscriptions was told"), Fixture.Listener->TimesRowToldRemoved(1, TAG_CatchUpFixture_Alpha), 1);
	TestEqual(TEXT("times the row with one subscription was told"), Fixture.Listener->TimesRowToldRemoved(2, TAG_CatchUpFixture_Alpha), 1);

	// No catch-up: a row that arrives after the fact stopped being true hears nothing about it.
	WatchRowRemoved(Fixture, TAG_CatchUpFixture_Root, 3);
	TestEqual(TEXT("times a row subscribed afterwards was told"), Fixture.Listener->TimesRowToldRemoved(3, TAG_CatchUpFixture_Alpha), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWorldStateBoundValue_ASubscriptionWithNothingToCallReturnsNoHandle,
	"SimpleCore.WorldState.BoundValue.ASubscriptionWithNothingToCallReturnsNoHandle", CatchUpTestFlags)
bool FWorldStateBoundValue_ASubscriptionWithNothingToCallReturnsNoHandle::RunTest(const FString& Parameters)
{
	FLiveCatchUpFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;

	UFactCatchUpTestListener* const NoListener = nullptr;
	const FRowFactAddedHandler NoAddedHandler = nullptr;
	const FRowFactRemovedHandler NoRemovedHandler = nullptr;
	UWorldStateSubsystem* Facts = Fixture.WorldState;
	UFactCatchUpTestListener* Listener = Fixture.Listener.Get();
	Facts->AddFact(TAG_CatchUpFixture_Alpha);

	const FRowFactAddedHandler OnAdded = &UFactCatchUpTestListener::HandleRowFact;
	const FRowFactRemovedHandler OnRemoved = &UFactCatchUpTestListener::HandleRowFactRemoved;
	TestFalse(TEXT("Added, no listener"), Facts->SubscribeToFactAdded(TAG_CatchUpFixture_Root, NoListener, OnAdded, 1).IsValid());
	TestFalse(TEXT("Added, no function"), Facts->SubscribeToFactAdded(TAG_CatchUpFixture_Root, Listener, NoAddedHandler, 1).IsValid());
	TestFalse(TEXT("Added, no tag"), Facts->SubscribeToFactAdded(FGameplayTag(), Listener, OnAdded, 1).IsValid());
	TestFalse(TEXT("Removed, no listener"), Facts->SubscribeToFactRemoved(TAG_CatchUpFixture_Root, NoListener, OnRemoved, 1).IsValid());
	TestFalse(TEXT("Removed, no function"), Facts->SubscribeToFactRemoved(TAG_CatchUpFixture_Root, Listener, NoRemovedHandler, 1).IsValid());
	TestFalse(TEXT("Removed, no tag"), Facts->SubscribeToFactRemoved(FGameplayTag(), Listener, OnRemoved, 1).IsValid());

	Facts->RemoveFact(TAG_CatchUpFixture_Alpha);
	TestEqual(TEXT("calls about a fact already true"), Listener->RowsTold.Num(), 0);
	TestEqual(TEXT("calls about a fact becoming false"), Listener->RowsToldRemoved.Num(), 0);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS


// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#if WITH_DEV_AUTOMATION_TESTS

#include "Engine/Engine.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "Misc/AutomationTest.h"
#include "TimerManager.h"
#include "Components/QuestGiverComponent.h"
#include "Components/QuestObserverComponent.h"
#include "Components/QuestTriggerComponent.h"
#include "Events/QuestActivatedEvent.h"
#include "Events/QuestDeactivatedEvent.h"
#include "Events/QuestEnabledEvent.h"
#include "Events/QuestEndedEvent.h"
#include "Events/QuestPrereqStatusFlippedEvent.h"
#include "Events/QuestStartedEvent.h"
#include "Subsystems/QuestStateSubsystem.h"
#include "Subsystems/SignalSubsystem.h"
#include "Subsystems/WorldStateSubsystem.h"
#include "Tests/QuestObserverDedupeTestTypes.h"
#include "UObject/GCObjectScopeGuard.h"
#include "UObject/StrongObjectPtr.h"
#include "Utilities/QuestTagComposer.h"
#include "Utilities/ScopedFixtureGameplayTags.h"

/**
 * A parent and two children, plus the lifecycle facts a reconstruction reads. The state tags have to be registered too:
 * catch-up asks the tag manager for them by name, and an unregistered name comes back invalid. Each fixture registers all
 * of them for each test, so outside a test none of them exist and no project's tag pickers list them.
 */
namespace
{
	FGameplayTag TAG_ObsFixture_Root;
	FGameplayTag TAG_ObsFixture_Child;
	FGameplayTag TAG_ObsFixture_Sibling;
	FGameplayTag TAG_ObsFixture_ChildStarted;
	FGameplayTag TAG_ObsFixture_ChildLive;
	FGameplayTag TAG_ObsFixture_ChildPendingGiver;
	FGameplayTag TAG_ObsFixture_SiblingStarted;
	FGameplayTag TAG_ObsFixture_SiblingLive;
	FGameplayTag TAG_ObsFixture_Fact;

	struct FObsFixtureTags : FScopedFixtureGameplayTags
	{
		FObsFixtureTags() : FScopedFixtureGameplayTags(UE_PLUGIN_NAME, UE_MODULE_NAME, {
			{ TAG_ObsFixture_Root,         TEXT("SimpleQuest.Questline.ObsFixture") },
			{ TAG_ObsFixture_Child,        TEXT("SimpleQuest.Questline.ObsFixture.Child") },
			{ TAG_ObsFixture_Sibling,      TEXT("SimpleQuest.Questline.ObsFixture.Sibling") },
			{ TAG_ObsFixture_ChildStarted, TEXT("SimpleQuest.State.ObsFixture.Child.Started") },
			{ TAG_ObsFixture_ChildLive,    TEXT("SimpleQuest.State.ObsFixture.Child.Live") },
			{ TAG_ObsFixture_ChildPendingGiver, TEXT("SimpleQuest.State.ObsFixture.Child.PendingGiver") },
			{ TAG_ObsFixture_SiblingStarted, TEXT("SimpleQuest.State.ObsFixture.Sibling.Started") },
			{ TAG_ObsFixture_SiblingLive,  TEXT("SimpleQuest.State.ObsFixture.Sibling.Live") },
			{ TAG_ObsFixture_Fact,         TEXT("SimpleQuest.ObsFixtureFact") } })
		{
		}
	};
}

/**
 * Friend shim. Registration and the observed map are protected, and KnownQuests is manager-only, so the fixture
 * reaches both through here rather than standing up a world, a manager, and a compiled graph.
 */
class FQuestObserverDedupeTestAccess
{
public:
	static void SetBus(UQuestObserverComponent* Component, USignalSubsystem* Signals) { Component->SignalSubsystem = Signals; }
	static void SetObserved(UQuestObserverComponent* Component, const TMap<FGameplayTag, FObservedQuestEventSettings>& Tags)
	{
		Component->ObservedTags = Tags;
	}
	static void Register(UQuestObserverComponent* Component) { Component->RegisterQuestObserver(); }

	/** Catch-up reads the subsystems from the owning world, which a bare NewObject'd component has none of, so the
	 *  fixture hands them in directly. SubscriptionHandlesByTag is seeded because the fan-out treats its absence as
	 *  "this tag was unsubscribed mid-pass" and bails. */
	static void CatchUp(UQuestObserverComponent* Component, const FGameplayTag Tag, const FObservedQuestEventSettings& Settings,
		UWorldStateSubsystem* WorldState, UQuestStateSubsystem* QuestState, TSet<FGameplayTag>* Pass)
	{
		Component->SubscriptionHandlesByTag.FindOrAdd(Tag);
		Component->CatchUpSingleTag(Tag, Settings, WorldState, QuestState, Pass);
	}

	static void KnowTag(UQuestStateSubsystem* QuestState, const FGameplayTag Tag) { QuestState->RegisterQuestTag(Tag, true); }

	static bool ListsAsActive(const UQuestObserverComponent* Component, const FGameplayTag Tag) { return Component->ActiveQuestTags.HasTagExact(Tag); }
};

namespace
{
	constexpr EAutomationTestFlags ObsTestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	struct FObsFixture
	{
		FObsFixtureTags Tags;   // first, so the tags exist before anything else in the fixture is built
		UGameInstance* GameInstance = nullptr;
		USignalSubsystem* Signals = nullptr;
		UWorldStateSubsystem* WorldState = nullptr;
		UQuestStateSubsystem* QuestState = nullptr;
		UQuestObserverComponent* Observer = nullptr;
		UQuestObserverDedupeSink* Sink = nullptr;

		FObsFixture()
		{
			GameInstance = NewObject<UGameInstance>(GetTransientPackage(), UGameInstance::StaticClass());
			Signals      = NewObject<USignalSubsystem>(GameInstance);
			WorldState   = NewObject<UWorldStateSubsystem>(GameInstance);
			QuestState   = NewObject<UQuestStateSubsystem>(GameInstance);
			Observer     = NewObject<UQuestObserverComponent>(GameInstance);
			Sink         = NewObject<UQuestObserverDedupeSink>(GameInstance);

			FQuestObserverDedupeTestAccess::SetBus(Observer, Signals);
			Observer->OnAnyQuestEvent.AddDynamic(Sink, &UQuestObserverDedupeSink::OnAny);
		}

		bool IsValid() const { return GameInstance && Signals && WorldState && QuestState && Observer && Sink; }

		/** An ancestor that hears descendants, and one of those descendants listed in its own right. */
		static TMap<FGameplayTag, FObservedQuestEventSettings> OverlappingPair()
		{
			FObservedQuestEventSettings Ancestor;
			Ancestor.Routing = FSignalRoutingDefaults::HierarchicalSubscribe;
			Ancestor.bObserveStarted = true;

			FObservedQuestEventSettings Descendant;
			Descendant.Routing = FSignalRoutingDefaults::ExactOnly;
			Descendant.bObserveStarted = true;

			return { { TAG_ObsFixture_Root, Ancestor }, { TAG_ObsFixture_Child, Descendant } };
		}
	};

	/**
	 * A real game instance and world, so a component registers the way it does in a game: its actor begins play, and it registers
	 * and catches up on the next tick. Child and Sibling have both started, so both have something to catch up on.
	 */
	struct FLiveObsFixture
	{
		FObsFixtureTags Tags;   // first, so the tags exist before anything else in the fixture is built
		TStrongObjectPtr<UGameInstance> GameInstance;
		TStrongObjectPtr<UQuestObserverDedupeSink> Sink;
		USignalSubsystem* Signals = nullptr;
		UWorldStateSubsystem* WorldState = nullptr;
		AActor* Owner = nullptr;

		FLiveObsFixture()
			: GameInstance(NewObject<UGameInstance>(GEngine, UGameInstance::StaticClass()))
			, Sink(NewObject<UQuestObserverDedupeSink>())
		{
			GameInstance->InitializeStandalone();
			Signals = GameInstance->GetSubsystem<USignalSubsystem>();
			WorldState = GameInstance->GetSubsystem<UWorldStateSubsystem>();
			Owner = GameInstance->GetWorld()->SpawnActor<AActor>();
			UQuestStateSubsystem* QuestState = GameInstance->GetSubsystem<UQuestStateSubsystem>();
			if (!IsValid() || !QuestState) return;

			for (const FGameplayTag& Tag : { TAG_ObsFixture_Root, TAG_ObsFixture_Child, TAG_ObsFixture_Sibling })
			{
				FQuestObserverDedupeTestAccess::KnowTag(QuestState, Tag);
			}
			for (const FGameplayTag& Fact : { TAG_ObsFixture_ChildStarted, TAG_ObsFixture_ChildLive, TAG_ObsFixture_SiblingStarted,
				TAG_ObsFixture_SiblingLive, TAG_ObsFixture_Fact })
			{
				WorldState->AddFact(Fact);
			}
		}

		~FLiveObsFixture()
		{
			UWorld* World = GameInstance->GetWorld();
			GameInstance->Shutdown();
			if (World)
			{
				GEngine->DestroyWorldContext(World);
				World->DestroyWorld(false);
			}
		}

		bool IsValid() const { return Signals && WorldState && Owner; }

		/** An Observer, Giver, or Trigger that also watches the fixture's fact, reporting to the sink. */
		template<typename ComponentType>
		ComponentType* Add() const
		{
			ComponentType* Component = NewObject<ComponentType>(Owner);
			Component->RegisterComponent();
			Component->OnFactAdded.AddDynamic(Sink.Get(), &UQuestObserverDedupeSink::OnFact);
			Component->AddObservedFact(TAG_ObsFixture_Fact, FObservedFactSettings());
			return Component;
		}

		UQuestObserverComponent* AddObserver() const
		{
			UQuestObserverComponent* Observer = Add<UQuestObserverComponent>();
			Observer->OnAnyQuestEvent.AddDynamic(Sink.Get(), &UQuestObserverDedupeSink::OnAny);
			return Observer;
		}

		/** Begins play, then runs the next-tick timer that registers the component. Once per fixture: a timer manager ticks once a frame. */
		void Play() const
		{
			Owner->PostInitializeComponents();   // this world never does it, and without it the actor's end of play is skipped
			Owner->DispatchBeginPlay();
			GameInstance->GetTimerManager().Tick(0.1f);
		}

		void PublishStarted(const FGameplayTag Tag) const
		{
			Signals->PublishMessage<FQuestStartedEvent>(Tag, FQuestStartedEvent(Tag, FQuestEventPayload(), nullptr));
		}

		/** The default events, STARTED among them. */
		static FObservedQuestEventSettings WithRouting(const ESignalRoutingMode Routing = FSignalRoutingDefaults::ExactOnly)
		{
			FObservedQuestEventSettings Settings;
			Settings.Routing = Routing;
			return Settings;
		}
	};
}

// -------------------------------------------------------------------------------------------------
// The console's bug, at component level: one actor watching a questline AND a Step inside it.
// -------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestObserverDedupe_OverlappingTagsDeliverOnceLive,
	"SimpleQuest.Observer.Dedupe.OverlappingTagsDeliverOnceLive", ObsTestFlags)
bool FQuestObserverDedupe_OverlappingTagsDeliverOnceLive::RunTest(const FString& Parameters)
{
	FObsFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;
	FGCObjectScopeGuard Guard(Fixture.GameInstance);

	FQuestObserverDedupeTestAccess::SetObserved(Fixture.Observer, FObsFixture::OverlappingPair());
	FQuestObserverDedupeTestAccess::Register(Fixture.Observer);

	FQuestEventPayload Payload;
	Payload.NodeInfo.QuestTag = TAG_ObsFixture_Child;
	Fixture.Signals->PublishMessage<FQuestStartedEvent>(TAG_ObsFixture_Child,
		FQuestStartedEvent(TAG_ObsFixture_Child, Payload, nullptr));

	TestEqual(TEXT("the Step's STARTED is reported once, not once per matching subscription"),
		Fixture.Sink->CountFor(TAG_ObsFixture_Child, EQuestLifecycleEventType::Started), 1);
	return true;
}

// -------------------------------------------------------------------------------------------------
// The half the bus cannot fix: catch-up is a direct call, and the ancestor's fan-out covers the
// descendant the next entry is about to replay on its own.
// -------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestObserverDedupe_CatchUpReportsEachTagOnce,
	"SimpleQuest.Observer.Dedupe.CatchUpReportsEachTagOnce", ObsTestFlags)
bool FQuestObserverDedupe_CatchUpReportsEachTagOnce::RunTest(const FString& Parameters)
{
	FObsFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;
	FGCObjectScopeGuard Guard(Fixture.GameInstance);

	// A Step that has started, known to the registry so the ancestor's fan-out can find it.
	FQuestObserverDedupeTestAccess::KnowTag(Fixture.QuestState, TAG_ObsFixture_Root);
	FQuestObserverDedupeTestAccess::KnowTag(Fixture.QuestState, TAG_ObsFixture_Child);
	Fixture.WorldState->AddFact(TAG_ObsFixture_ChildStarted);
	Fixture.WorldState->AddFact(TAG_ObsFixture_ChildLive);

	// The registration pass, as RegisterQuestObserver runs it: most specific first, one shared seen-set.
	const TMap<FGameplayTag, FObservedQuestEventSettings> Observed = FObsFixture::OverlappingPair();
	TSet<FGameplayTag> Pass;
	FQuestObserverDedupeTestAccess::CatchUp(Fixture.Observer, TAG_ObsFixture_Child, Observed[TAG_ObsFixture_Child],
		Fixture.WorldState, Fixture.QuestState, &Pass);
	FQuestObserverDedupeTestAccess::CatchUp(Fixture.Observer, TAG_ObsFixture_Root, Observed[TAG_ObsFixture_Root],
		Fixture.WorldState, Fixture.QuestState, &Pass);

	TestEqual(TEXT("the Step's STARTED is replayed once across the whole pass"),
		Fixture.Sink->CountFor(TAG_ObsFixture_Child, EQuestLifecycleEventType::Started), 1);
	return true;
}

// -------------------------------------------------------------------------------------------------
// *** THE SABOTAGE CHECK. *** Deduplicating by anything coarser - per pass, per component, per event
// type - would pass both tests above and silence a second, unrelated tag. Two tags that do not
// overlap must both be reported.
// -------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestObserverDedupe_SeparateTagsBothReport,
	"SimpleQuest.Observer.Dedupe.SeparateTagsBothReport", ObsTestFlags)
bool FQuestObserverDedupe_SeparateTagsBothReport::RunTest(const FString& Parameters)
{
	FObsFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;
	FGCObjectScopeGuard Guard(Fixture.GameInstance);

	FObservedQuestEventSettings Exact;
	Exact.Routing = FSignalRoutingDefaults::ExactOnly;
	Exact.bObserveStarted = true;

	FQuestObserverDedupeTestAccess::SetObserved(Fixture.Observer,
		{ { TAG_ObsFixture_Child, Exact }, { TAG_ObsFixture_Sibling, Exact } });
	FQuestObserverDedupeTestAccess::Register(Fixture.Observer);

	FQuestEventPayload Payload;
	Fixture.Signals->PublishMessage<FQuestStartedEvent>(TAG_ObsFixture_Child,
		FQuestStartedEvent(TAG_ObsFixture_Child, Payload, nullptr));
	Fixture.Signals->PublishMessage<FQuestStartedEvent>(TAG_ObsFixture_Sibling,
		FQuestStartedEvent(TAG_ObsFixture_Sibling, Payload, nullptr));

	TestEqual(TEXT("the first tag reported"),  Fixture.Sink->CountFor(TAG_ObsFixture_Child,   EQuestLifecycleEventType::Started), 1);
	TestEqual(TEXT("the second tag reported"), Fixture.Sink->CountFor(TAG_ObsFixture_Sibling, EQuestLifecycleEventType::Started), 1);
	return true;
}

// -------------------------------------------------------------------------------------------------
// The component's opt-in for PREREQUISITE STATUS FLIPPED. The manager's own tests listen on the bus
// directly, so nothing in them would notice this path missing.
// -------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestObserver_ReportsPrerequisiteStatusFlipped,
	"SimpleQuest.Observer.ReportsPrerequisiteStatusFlipped", ObsTestFlags)
bool FQuestObserver_ReportsPrerequisiteStatusFlipped::RunTest(const FString& Parameters)
{
	FObsFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;
	FGCObjectScopeGuard Guard(Fixture.GameInstance);

	FObservedQuestEventSettings OptedIn;
	OptedIn.Routing = FSignalRoutingDefaults::ExactOnly;
	OptedIn.bObservePrerequisiteStatusFlipped = true;

	FObservedQuestEventSettings Default;
	Default.Routing = FSignalRoutingDefaults::ExactOnly;

	FQuestObserverDedupeTestAccess::SetObserved(Fixture.Observer,
		{ { TAG_ObsFixture_Child, OptedIn }, { TAG_ObsFixture_Sibling, Default } });
	FQuestObserverDedupeTestAccess::Register(Fixture.Observer);

	for (const FGameplayTag Tag : { TAG_ObsFixture_Child, TAG_ObsFixture_Sibling })
	{
		Fixture.Signals->PublishMessage<FQuestPrereqStatusFlippedEvent>(Tag,
			FQuestPrereqStatusFlippedEvent(Tag, FQuestEventPayload(), FQuestPrereqStatus()));
	}

	TestEqual(TEXT("reports for the tag that opted in"),
		Fixture.Sink->CountFor(TAG_ObsFixture_Child, EQuestLifecycleEventType::PrerequisiteStatusFlipped), 1);
	TestEqual(TEXT("reports for the tag left on its defaults"),
		Fixture.Sink->CountFor(TAG_ObsFixture_Sibling, EQuestLifecycleEventType::PrerequisiteStatusFlipped), 0);
	return true;
}

// -------------------------------------------------------------------------------------------------
// Registration takes the observed tags one at a time, and catching up on one can call a handler that edits the
// list. Which of two tags goes first isn't promised, so each handler here acts on whichever one it wasn't told about.
// -------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestObserverRegistration_ListChangesDuringCatchUp,
	"SimpleQuest.Observer.Registration.ListChangesDuringCatchUp", ObsTestFlags)
bool FQuestObserverRegistration_ListChangesDuringCatchUp::RunTest(const FString& Parameters)
{
	auto OtherThan = [](const FGameplayTag& Tag) { return Tag == TAG_ObsFixture_Child ? TAG_ObsFixture_Sibling : TAG_ObsFixture_Child; };
	{
		// Two quests are two events. With no handler changing the list, both are reported.
		FLiveObsFixture Fixture;
		if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;

		UQuestObserverComponent* Observer = Fixture.AddObserver();
		Observer->AddObservedTag(TAG_ObsFixture_Child, FLiveObsFixture::WithRouting());
		Observer->AddObservedTag(TAG_ObsFixture_Sibling, FLiveObsFixture::WithRouting());
		Fixture.Play();
		TestEqual(TEXT("nothing changed: reports for the first"), Fixture.Sink->CountFor(TAG_ObsFixture_Child, EQuestLifecycleEventType::Started), 1);
		TestEqual(TEXT("nothing changed: reports for the second"), Fixture.Sink->CountFor(TAG_ObsFixture_Sibling, EQuestLifecycleEventType::Started), 1);
	}
	{
		FLiveObsFixture Fixture;
		if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;

		UQuestObserverComponent* Observer = Fixture.AddObserver();
		Observer->AddObservedTag(TAG_ObsFixture_Child, FLiveObsFixture::WithRouting());
		Observer->AddObservedTag(TAG_ObsFixture_Sibling, FLiveObsFixture::WithRouting());
		Fixture.Sink->OnTold = [Observer, &OtherThan](const FGameplayTag Tag) { Observer->RemoveObservedTag(OtherThan(Tag)); };
		Fixture.Play();
		TestEqual(TEXT("the other tag, removed: reports from the catch-up"), Fixture.Sink->Total, 1);
		if (Fixture.Sink->Reports.IsEmpty()) return false;

		Fixture.PublishStarted(OtherThan(Fixture.Sink->Reports[0].QuestTag));
		TestEqual(TEXT("the other tag, removed: reports once it starts again"), Fixture.Sink->Total, 1);
	}
	{
		FLiveObsFixture Fixture;
		if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;

		UQuestObserverComponent* Observer = Fixture.AddObserver();
		Observer->AddObservedTag(TAG_ObsFixture_Child, FLiveObsFixture::WithRouting());
		Observer->AddObservedTag(TAG_ObsFixture_Sibling, FLiveObsFixture::WithRouting());
		Fixture.Sink->OnTold = [&Fixture, Observer, &OtherThan](const FGameplayTag Tag)
		{
			if (Fixture.Sink->Total == 1) { Observer->AddObservedTag(OtherThan(Tag), FLiveObsFixture::WithRouting()); }
		};
		Fixture.Play();
		TestEqual(TEXT("the other tag, added again: reports for the first"), Fixture.Sink->CountFor(TAG_ObsFixture_Child, EQuestLifecycleEventType::Started), 1);
		TestEqual(TEXT("the other tag, added again: reports for the second"), Fixture.Sink->CountFor(TAG_ObsFixture_Sibling, EQuestLifecycleEventType::Started), 1);
	}
	{
		FLiveObsFixture Fixture;
		if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;

		UQuestObserverComponent* Observer = Fixture.AddObserver();
		Observer->AddObservedTag(TAG_ObsFixture_Root, FLiveObsFixture::WithRouting(FSignalRoutingDefaults::HierarchicalSubscribe));
		Fixture.Sink->OnTold = [Observer](const FGameplayTag) { Observer->AddObservedTag(TAG_ObsFixture_Root, FLiveObsFixture::WithRouting()); };
		Fixture.Play();
		TestEqual(TEXT("its own tag, narrowed to the exact one: reports for the two below it"), Fixture.Sink->Total, 1);
	}
	return true;
}

// -------------------------------------------------------------------------------------------------
// The facts an Observer watches catch up first. A handler told about one can already add a quest tag, which the
// quest half then registers with the rest.
// -------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestObserverRegistration_AFactHandlerAddsATag,
	"SimpleQuest.Observer.Registration.AFactHandlerAddsATag", ObsTestFlags)
bool FQuestObserverRegistration_AFactHandlerAddsATag::RunTest(const FString& Parameters)
{
	FLiveObsFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;

	UQuestObserverComponent* Observer = Fixture.AddObserver();
	Fixture.Sink->OnFactTold = [Observer]() { Observer->AddObservedTag(TAG_ObsFixture_Child, FLiveObsFixture::WithRouting()); };
	Fixture.Play();
	TestEqual(TEXT("reports from the catch-up"), Fixture.Sink->Total, 1);
	Fixture.PublishStarted(TAG_ObsFixture_Child);
	TestEqual(TEXT("reports once it starts again"), Fixture.Sink->Total, 2);
	return true;
}

// -------------------------------------------------------------------------------------------------
// A Blueprint child of the component can call Register Quest Observer itself. What it registered before is replaced.
// -------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestObserverRegistration_RegisteringAgainStartsOver,
	"SimpleQuest.Observer.Registration.RegisteringAgainStartsOver", ObsTestFlags)
bool FQuestObserverRegistration_RegisteringAgainStartsOver::RunTest(const FString& Parameters)
{
	FLiveObsFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;

	UQuestObserverComponent* Observer = Fixture.AddObserver();
	Observer->AddObservedTag(TAG_ObsFixture_Child, FLiveObsFixture::WithRouting());
	Fixture.Play();
	FQuestObserverDedupeTestAccess::Register(Observer);
	TestEqual(TEXT("the same list: reports, one for each registration"), Fixture.Sink->Total, 2);

	FQuestObserverDedupeTestAccess::SetObserved(Observer, { { TAG_ObsFixture_Sibling, FLiveObsFixture::WithRouting() } });
	FQuestObserverDedupeTestAccess::Register(Observer);
	const int32 ReportsBefore = Fixture.Sink->Total;
	Fixture.PublishStarted(TAG_ObsFixture_Child);
	TestEqual(TEXT("a new list: reports for a tag it no longer has"), Fixture.Sink->Total - ReportsBefore, 0);
	Fixture.PublishStarted(TAG_ObsFixture_Sibling);
	TestEqual(TEXT("a new list: reports for a tag it has"), Fixture.Sink->Total - ReportsBefore, 1);
	return true;
}

// -------------------------------------------------------------------------------------------------
// "If this already happened, destroy me." A handler that does it ends the component, and whatever it had yet to
// register or catch up on goes with it.
// -------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestObserverRegistration_DestroyingTheOwnerEndsIt,
	"SimpleQuest.Observer.Registration.DestroyingTheOwnerEndsIt", ObsTestFlags)
bool FQuestObserverRegistration_DestroyingTheOwnerEndsIt::RunTest(const FString& Parameters)
{
	for (const bool bByAFact : { false, true })
	{
		const TCHAR* When = bByAFact ? TEXT("by the fact handler") : TEXT("by the first quest event");
		const int32 Expected = bByAFact ? 0 : 1;
		{
			FLiveObsFixture Fixture;
			if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;

			if (bByAFact) { Fixture.Sink->OnFactTold = [&Fixture]() { Fixture.Owner->Destroy(); }; }
			else { Fixture.Sink->OnTold = [&Fixture](const FGameplayTag) { Fixture.Owner->Destroy(); }; }
			UQuestObserverComponent* Observer = Fixture.AddObserver();
			Observer->AddObservedTag(TAG_ObsFixture_Child, FLiveObsFixture::WithRouting());
			Observer->AddObservedTag(TAG_ObsFixture_Sibling, FLiveObsFixture::WithRouting());
			Fixture.Play();
			TestEqual(FString::Printf(TEXT("Observer, destroyed %s: reports"), When), Fixture.Sink->Total, Expected);
		}
		{
			FLiveObsFixture Fixture;
			if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;

			if (bByAFact) { Fixture.Sink->OnFactTold = [&Fixture]() { Fixture.Owner->Destroy(); }; }
			else { Fixture.Sink->OnTold = [&Fixture](const FGameplayTag) { Fixture.Owner->Destroy(); }; }
			UQuestTriggerComponent* Trigger = Fixture.Add<UQuestTriggerComponent>();
			Trigger->OnQuestTriggerActivated.AddDynamic(Fixture.Sink.Get(), &UQuestObserverDedupeSink::OnTriggerActivated);
			Trigger->AddTagsToTrigger(FGameplayTagContainer::CreateFromArray(TArray<FGameplayTag>{ TAG_ObsFixture_Child, TAG_ObsFixture_Sibling }));
			Fixture.Play();
			TestEqual(FString::Printf(TEXT("Trigger, destroyed %s: Steps activated"), When), Fixture.Sink->TriggersActivated, Expected);
		}
		if (bByAFact)
		{
			FLiveObsFixture Fixture;
			if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;

			Fixture.WorldState->AddFact(TAG_ObsFixture_ChildPendingGiver);
			Fixture.Sink->OnFactTold = [&Fixture]() { Fixture.Owner->Destroy(); };
			UQuestGiverComponent* Giver = Fixture.Add<UQuestGiverComponent>();
			Giver->OnGiveAvailabilityChanged.AddDynamic(Fixture.Sink.Get(), &UQuestObserverDedupeSink::OnAvailabilityChanged);
			Giver->AddTagsToGive(FGameplayTagContainer(TAG_ObsFixture_Child));
			Fixture.Play();
			TestEqual(FString::Printf(TEXT("Giver, destroyed %s: availability changes"), When), Fixture.Sink->AvailabilityChanges, 0);
		}
	}
	return true;
}

// -------------------------------------------------------------------------------------------------
// Active Quest Tags is a list a Blueprint reads. A quest goes on it at the first of ACTIVATED, ENABLED, and STARTED the component
// hears, whether it hears that live or while catching up, and comes off it at COMPLETED or DEACTIVATED.
// -------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestObserver_ActiveQuestTagsListsAQuestHeardLive,
	"SimpleQuest.Observer.ActiveQuestTagsListsAQuestThatStartsWhileTheComponentWatches", ObsTestFlags)
bool FQuestObserver_ActiveQuestTagsListsAQuestHeardLive::RunTest(const FString& Parameters)
{
	using FAccess = FQuestObserverDedupeTestAccess;
	enum class EFirst { Activated, Enabled, Started };
	struct FCase { const TCHAR* Name; EFirst First; bool bEndsByCompleting; };
	const FCase Cases[] = {
		{ TEXT("ACTIVATED, then COMPLETED: "), EFirst::Activated, true },
		{ TEXT("ENABLED, then DEACTIVATED: "), EFirst::Enabled, false },
		{ TEXT("STARTED, then COMPLETED: "), EFirst::Started, true },
		{ TEXT("STARTED, then DEACTIVATED: "), EFirst::Started, false },
	};
	for (const FCase& Each : Cases)
	{
		const FString Case = Each.Name;
		FLiveObsFixture Fixture;
		if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;

		// Root has not started, so catching up has nothing to say about it.
		FObservedQuestEventSettings Settings = FLiveObsFixture::WithRouting();
		Settings.bObserveActivated = true;
		Settings.bObserveDeactivated = true;
		UQuestObserverComponent* Observer = Fixture.AddObserver();
		Observer->AddObservedTag(TAG_ObsFixture_Root, Settings);
		Fixture.Play();
		if (!TestFalse(*(Case + TEXT("Root is listed before anything happens to it")), FAccess::ListsAsActive(Observer, TAG_ObsFixture_Root))) return false;

		const FGameplayTag Root = TAG_ObsFixture_Root;
		switch (Each.First)
		{
		case EFirst::Activated: Fixture.Signals->PublishMessage<FQuestActivatedEvent>(Root, FQuestActivatedEvent(Root)); break;
		case EFirst::Enabled:   Fixture.Signals->PublishMessage<FQuestEnabledEvent>(Root, FQuestEnabledEvent(Root)); break;
		default:                Fixture.PublishStarted(Root); break;
		}
		TestTrue(*(Case + TEXT("Root is listed once the first is heard")), FAccess::ListsAsActive(Observer, Root));

		if (Each.bEndsByCompleting)
		{
			Fixture.Signals->PublishMessage<FQuestEndedEvent>(Root, FQuestEndedEvent(Root, FGameplayTag(), EQuestResolutionSource::Graph));
		}
		else
		{
			Fixture.Signals->PublishMessage<FQuestDeactivatedEvent>(Root, FQuestDeactivatedEvent(Root, EDeactivationSource::External));
		}
		TestFalse(*(Case + TEXT("Root is listed once the second is heard")), FAccess::ListsAsActive(Observer, Root));
	}
	return true;
}

#endif


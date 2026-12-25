// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#if WITH_DEV_AUTOMATION_TESTS

#include "BlueprintAsync/QuestLifecycleObserver.h"
#include "EdGraph/EdGraph.h"
#include "EdGraphSchema_K2.h"
#include "Engine/Blueprint.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "Events/QuestActivatedEvent.h"
#include "Events/QuestActivationFailedEvent.h"
#include "Events/QuestBlockedEvent.h"
#include "Events/QuestDeactivatedEvent.h"
#include "Events/QuestDisabledEvent.h"
#include "Events/QuestEnabledEvent.h"
#include "Events/QuestEndedEvent.h"
#include "Events/QuestGiveBlockedEvent.h"
#include "Events/QuestPrereqStatusFlippedEvent.h"
#include "Events/QuestProgressEvent.h"
#include "Events/QuestProgressRefusedEvent.h"
#include "Events/QuestStartedEvent.h"
#include "Events/QuestUnblockedEvent.h"
#include "GameFramework/Actor.h"
#include "K2Node_CallFunction.h"
#include "K2Node_CustomEvent.h"
#include "K2Nodes/K2Node_ObserveQuestLifecycle.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Misc/AutomationTest.h"
#include "Subsystems/SignalSubsystem.h"
#include "Tests/AutomationCommon.h"
#include "UObject/Package.h"
#include "UObject/UnrealType.h"
#include "Utilities/ScopedFixtureGameplayTags.h"

namespace QuestObserveNodeTest
{
	constexpr EAutomationTestFlags Flags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	/** One event the node can listen for: the name of its output pin, and how to publish it. */
	struct FObservableEvent
	{
		FName Pin;
		TFunction<void(USignalSubsystem&, FGameplayTag)> Publish;
	};

	TArray<FObservableEvent> ObservableEvents()
	{
		const FQuestEventPayload Payload;
		const TArray<FQuestActivationBlocker> Blockers;
		return {
			{ TEXT("OnActivated"),        [=](USignalSubsystem& Bus, FGameplayTag Quest) { Bus.PublishMessage(Quest, FQuestActivatedEvent(Quest, Payload, FQuestPrereqStatus())); } },
			{ TEXT("OnEnabled"),          [=](USignalSubsystem& Bus, FGameplayTag Quest) { Bus.PublishMessage(Quest, FQuestEnabledEvent(Quest, Payload)); } },
			{ TEXT("OnDisabled"),         [=](USignalSubsystem& Bus, FGameplayTag Quest) { Bus.PublishMessage(Quest, FQuestDisabledEvent(Quest, Payload)); } },
			{ TEXT("OnGiveBlocked"),      [=](USignalSubsystem& Bus, FGameplayTag Quest) { Bus.PublishMessage(Quest, FQuestGiveBlockedEvent(Quest, Blockers, nullptr)); } },
			{ TEXT("OnActivationFailed"), [=](USignalSubsystem& Bus, FGameplayTag Quest) { Bus.PublishMessage(Quest, FQuestActivationFailedEvent(Quest, Quest.GetTagName(), EQuestActivationBlocker::Blocked)); } },
			{ TEXT("OnStarted"),          [=](USignalSubsystem& Bus, FGameplayTag Quest) { Bus.PublishMessage(Quest, FQuestStartedEvent(Quest, Payload)); } },
			{ TEXT("OnPrerequisiteStatusFlipped"), [=](USignalSubsystem& Bus, FGameplayTag Quest) { Bus.PublishMessage(Quest, FQuestPrereqStatusFlippedEvent(Quest, Payload, FQuestPrereqStatus())); } },
			{ TEXT("OnProgress"),         [=](USignalSubsystem& Bus, FGameplayTag Quest) { Bus.PublishMessage(Quest, FQuestProgressEvent(Quest, Payload)); } },
			{ TEXT("OnProgressRefused"),  [=](USignalSubsystem& Bus, FGameplayTag Quest) { Bus.PublishMessage(Quest, FQuestProgressRefusedEvent(Quest, Blockers, FQuestObjectiveTriggerContext())); } },
			{ TEXT("OnCompleted"),        [=](USignalSubsystem& Bus, FGameplayTag Quest) { Bus.PublishMessage(Quest, FQuestEndedEvent(Quest, FGameplayTag(), EQuestResolutionSource::Graph)); } },
			{ TEXT("OnDeactivated"),      [=](USignalSubsystem& Bus, FGameplayTag Quest) { Bus.PublishMessage(Quest, FQuestDeactivatedEvent(Quest, EDeactivationSource::External)); } },
			{ TEXT("OnBlocked"),          [=](USignalSubsystem& Bus, FGameplayTag Quest) { Bus.PublishMessage(Quest, FQuestBlockedEvent(Quest, EDeactivationSource::External)); } },
			{ TEXT("OnUnblocked"),        [=](USignalSubsystem& Bus, FGameplayTag Quest) { Bus.PublishMessage(Quest, FQuestUnblockedEvent(Quest, EDeactivationSource::External)); } },
		};
	}

	/** A call to one of Class's functions, added to Graph. */
	UK2Node_CallFunction* AddCall(UEdGraph* Graph, UClass* Class, FName Function)
	{
		FGraphNodeCreator<UK2Node_CallFunction> Creator(*Graph);
		UK2Node_CallFunction* Node = Creator.CreateNode(false);
		Node->SetFromFunction(Class->FindFunctionByName(Function));
		Creator.Finalize();
		return Node;
	}

	/** A custom event, which a test calls by name on the spawned actor, added to Graph. */
	UK2Node_CustomEvent* AddCustomEvent(UEdGraph* Graph, FName EventName)
	{
		FGraphNodeCreator<UK2Node_CustomEvent> Creator(*Graph);
		UK2Node_CustomEvent* Node = Creator.CreateNode(false);
		Node->CustomFunctionName = EventName;
		Creator.Finalize();
		return Node;
	}

	/**
	 * Compiles an Actor Blueprint built around one Observe Quest Lifecycle node that has a single event ticked. Its "Listen" event runs the
	 * node, the ticked event's pin hides the actor, and its "StopListening" event calls Cancel on the node's Subscription pin. So an actor
	 * that is hidden has heard the event. Null if the Blueprint has any compile error or warning, or if the node lacks a pin.
	 */
	UClass* CompileListener(FAutomationTestBase& Test, FGameplayTag Quest, FName EventPin)
	{
		UPackage* Package = GetTransientPackage();
		UBlueprint* Blueprint = FKismetEditorUtilities::CreateBlueprint(AActor::StaticClass(), Package,
			MakeUniqueObjectName(Package, UBlueprint::StaticClass(), TEXT("BP_ObserveNodeTest")), BPTYPE_Normal,
			UBlueprint::StaticClass(), UBlueprintGeneratedClass::StaticClass());
		Blueprint->ClearFlags(RF_Standalone);
		UEdGraph* Graph = FBlueprintEditorUtils::FindEventGraph(Blueprint);
		if (!Test.TestNotNull(TEXT("the Blueprint's event graph"), Graph)) return nullptr;

		FGraphNodeCreator<UK2Node_ObserveQuestLifecycle> ObserveCreator(*Graph);
		UK2Node_ObserveQuestLifecycle* Observe = ObserveCreator.CreateNode(false);
		for (TFieldIterator<FBoolProperty> It(UK2Node_ObserveQuestLifecycle::StaticClass(), EFieldIteratorFlags::ExcludeSuper); It; ++It)
		{
			It->SetPropertyValue_InContainer(Observe, It->GetFName() == FName(*(TEXT("bExpose") + EventPin.ToString())));
		}
		ObserveCreator.Finalize();

		UEdGraphPin* QuestPin = Observe->FindPin(TEXT("QuestTag"), EGPD_Input);   // an output pin has the same name
		UEdGraphPin* HeardPin = Observe->FindPin(EventPin);
		UEdGraphPin* const* SubscriptionPin = Observe->Pins.FindByPredicate([](const UEdGraphPin* Pin)
		{
			return Pin->Direction == EGPD_Output && Pin->PinType.PinSubCategoryObject == UQuestLifecycleObserver::StaticClass();
		});
		if (!Test.TestTrue(*FString::Printf(TEXT("the node has its Quest Tag, %s, and Subscription pins"), *EventPin.ToString()),
			QuestPin && HeardPin && SubscriptionPin)) return nullptr;
		QuestPin->DefaultValue = FString::Printf(TEXT("(TagName=\"%s\")"), *Quest.ToString());

		UK2Node_CallFunction* Hide = AddCall(Graph, AActor::StaticClass(), GET_FUNCTION_NAME_CHECKED(AActor, SetActorHiddenInGame));
		Hide->FindPinChecked(TEXT("bNewHidden"))->DefaultValue = TEXT("true");
		HeardPin->MakeLinkTo(Hide->GetExecPin());

		UK2Node_CallFunction* Cancel = AddCall(Graph, UQuestLifecycleObserver::StaticClass(), GET_FUNCTION_NAME_CHECKED(UQuestLifecycleObserver, Cancel));
		(*SubscriptionPin)->MakeLinkTo(Cancel->FindPinChecked(UEdGraphSchema_K2::PN_Self));

		AddCustomEvent(Graph, TEXT("Listen"))->FindPinChecked(UEdGraphSchema_K2::PN_Then)->MakeLinkTo(Observe->GetExecPin());
		AddCustomEvent(Graph, TEXT("StopListening"))->FindPinChecked(UEdGraphSchema_K2::PN_Then)->MakeLinkTo(Cancel->GetExecPin());

		FKismetEditorUtilities::CompileBlueprint(Blueprint, EBlueprintCompileOptions::SkipGarbageCollection);
		if (!Test.TestTrue(*FString::Printf(TEXT("a Blueprint listening for %s compiles with no errors or warnings"), *EventPin.ToString()),
			Blueprint->Status == BS_UpToDate)) return nullptr;
		return Blueprint->GeneratedClass;
	}

	/** Runs one of the listener Blueprint's custom events on Actor. */
	void Call(AActor* Actor, FName EventName)
	{
		Actor->ProcessEvent(Actor->FindFunctionChecked(EventName), nullptr);
	}
}

/**
 * Observe Quest Lifecycle hears every event it offers, when that event is ticked in its Details panel. Each event gets a Blueprint of its
 * own with only that event ticked, compiled, spawned, and played, because what is ticked only reaches the game through the compiled node.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestObserveNode_HearsTickedEvents, "SimpleQuest.ObserveNode.HearsEachTickedEvent", QuestObserveNodeTest::Flags)
bool FQuestObserveNode_HearsTickedEvents::RunTest(const FString& Parameters)
{
	using namespace QuestObserveNodeTest;

	FGameplayTag Quest;
	const FScopedFixtureGameplayTags FixtureTags(TEXT("SimpleQuest"), TEXT("SimpleQuest"), { { Quest, TEXT("SimpleQuest.Questline.ObserveNodeFixture") } });

	FTestWorldWrapper World;
	if (!TestTrue(TEXT("the test world starts play"), World.CreateTestWorld(EWorldType::Game) && World.BeginPlayInTestWorld())) return false;
	USignalSubsystem* Bus = World.GetTestWorld()->GetGameInstance()->GetSubsystem<USignalSubsystem>();
	if (!TestNotNull(TEXT("the test world's signal bus"), Bus)) return false;

	const TArray<FObservableEvent> Events = ObservableEvents();
	for (const FObservableEvent& Event : Events)
	{
		UClass* ListenerClass = CompileListener(*this, Quest, Event.Pin);
		if (!ListenerClass) continue;

		AActor* Listener = World.GetTestWorld()->SpawnActor<AActor>(ListenerClass);
		Call(Listener, TEXT("Listen"));
		TestFalse(*FString::Printf(TEXT("%s has not fired before its event is published"), *Event.Pin.ToString()), Listener->IsHidden());
		Event.Publish(*Bus, Quest);
		TestTrue(*FString::Printf(TEXT("%s fires when its event is published"), *Event.Pin.ToString()), Listener->IsHidden());
	}

	// An event added to the node later has to be added to the list above too
	int32 EventsOnTheNode = 0;
	for (TFieldIterator<FMulticastDelegateProperty> It(UQuestLifecycleObserver::StaticClass(), EFieldIteratorFlags::ExcludeSuper); It; ++It) ++EventsOnTheNode;
	TestEqual(TEXT("the number of events tested is the number the node offers"), Events.Num(), EventsOnTheNode);
	return true;
}

/** Cancel, called on the node's Subscription pin, stops that listener and no other. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestObserveNode_CancelStopsListening, "SimpleQuest.ObserveNode.CancelStopsListening", QuestObserveNodeTest::Flags)
bool FQuestObserveNode_CancelStopsListening::RunTest(const FString& Parameters)
{
	using namespace QuestObserveNodeTest;

	FGameplayTag Quest;
	const FScopedFixtureGameplayTags FixtureTags(TEXT("SimpleQuest"), TEXT("SimpleQuest"), { { Quest, TEXT("SimpleQuest.Questline.ObserveNodeFixture") } });

	FTestWorldWrapper World;
	if (!TestTrue(TEXT("the test world starts play"), World.CreateTestWorld(EWorldType::Game) && World.BeginPlayInTestWorld())) return false;
	USignalSubsystem* Bus = World.GetTestWorld()->GetGameInstance()->GetSubsystem<USignalSubsystem>();
	UClass* ListenerClass = CompileListener(*this, Quest, TEXT("OnCompleted"));
	if (!TestNotNull(TEXT("the test world's signal bus"), Bus) || !ListenerClass) return false;

	AActor* Listening = World.GetTestWorld()->SpawnActor<AActor>(ListenerClass);
	AActor* Stopped = World.GetTestWorld()->SpawnActor<AActor>(ListenerClass);
	Call(Listening, TEXT("Listen"));
	Call(Stopped, TEXT("Listen"));
	Call(Stopped, TEXT("StopListening"));
	Bus->PublishMessage(Quest, FQuestEndedEvent(Quest, FGameplayTag(), EQuestResolutionSource::Graph));

	TestTrue(TEXT("the listener that never cancelled hears the quest complete"), Listening->IsHidden());
	TestFalse(TEXT("the listener that cancelled does not"), Stopped->IsHidden());
	return true;
}

#endif


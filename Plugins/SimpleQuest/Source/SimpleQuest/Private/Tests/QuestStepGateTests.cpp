// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#if WITH_DEV_AUTOMATION_TESTS

#include "Misc/AutomationTest.h"
#include "Tests/AutomationCommon.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "SimpleQuestLog.h"
#include "Components/QuestTriggerComponent.h"
#include "Events/QuestActivationRequestEvent.h"
#include "Events/QuestBlockRequestEvent.h"
#include "Events/QuestClearBlockRequestEvent.h"
#include "Events/QuestDeactivateRequestEvent.h"
#include "Events/QuestGivenEvent.h"
#include "Events/QuestGiverRegisteredEvent.h"
#include "Events/QuestTriggerFiredEvent.h"
#include "Quests/QuestStep.h"
#include "Quests/QuestlineGraph.h"
#include "Quests/Types/QuestAdvancementHold.h"
#include "Quests/Types/QuestStepEnums.h"
#include "Subsystems/QuestManagerSubsystem.h"
#include "Subsystems/QuestStateSubsystem.h"
#include "Subsystems/SignalSubsystem.h"
#include "Subsystems/WorldStateSubsystem.h"
#include "Tests/QuestStepGateTestTypes.h"
#include "Utilities/QuestCatchUpFanout.h"
#include "Utilities/QuestLifecycleQuery.h"
#include "Utilities/QuestTagComposer.h"
#include "Utilities/ScopedFixtureGameplayTags.h"

/**
 * Friend shim, declared on UQuestManagerSubsystem, UQuestlineGraph, and UQuestStep. The tests build their questline in code
 * instead of compiling an asset, so this writes the fields the compiler writes and hands the graph to the registration a
 * loaded questline goes through. Everything after that - starts, gives, facts, blocks - travels the bus.
 */
class FQuestStepGateTestAccess
{
public:
	static void SetIdentity(UQuestlineGraph* Graph, const FGameplayTag Identity) { Graph->CompiledIdentityTag = Identity.GetTagName(); }
	static void AddNode(UQuestlineGraph* Graph, const FGameplayTag NodeTag, UQuestNodeBase* Node)
	{
		Graph->CompiledNodes.Add(NodeTag.GetTagName(), Node);
	}

	static void SetObjectiveClass(UQuestStep* Step, UClass* Class)              { Step->QuestObjective = TSoftClassPtr<UQuestObjective>(Class); }
	static void SetNumberOfElements(UQuestStep* Step, const int32 Count)        { Step->NumberOfElements = Count; }
	static void SetGateMode(UQuestStep* Step, const EPrerequisiteGateMode Mode) { Step->PrerequisiteGateMode = Mode; }
	static FPrerequisiteExpression& Prerequisites(UQuestStep* Step)             { return Step->PrerequisiteExpression; }

	static void Register(UQuestManagerSubsystem* M, UQuestlineGraph* Graph)              { M->RegisterQuestlineGraph(Graph); }
	static void Restore(UQuestManagerSubsystem* M, UQuestlineGraph* Graph)               { M->RestoreQuestlineGraph(Graph); }
	static FQuestAdvancementHold Hold(UQuestManagerSubsystem* M, const FGameplayTag Tag) { return M->HoldQuestAdvancement(Tag, TEXT("StepGateTest")); }
	static void Release(UQuestManagerSubsystem* M, const FQuestAdvancementHold& Hold)    { M->ReleaseQuestAdvancement(Hold); }
	static bool IsHoldingCompletion(const UQuestManagerSubsystem* M, const FGameplayTag Tag) { return M->DeferredCompletions.Contains(Tag); }

	/** What TryFireAllDeferredCompletions does for each Step in its snapshot, asked for one Step directly. */
	static void TryFireHeldCompletion(UQuestManagerSubsystem* M, const FGameplayTag Tag) { M->TryFireDeferredCompletion(Tag); }
};

namespace QuestStepGateTest
{
	constexpr EAutomationTestFlags Flags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	/**
	 * Fixture tags, registered per test and gone when it ends (see FScopedFixtureGameplayTags). Gated and Source are two
	 * Steps of one questline. Each needs every State fact and its path fact registered, because the manager writes them as
	 * the Step runs: an unregistered State fact is dropped silently, and an unregistered path fact logs a Warning, which
	 * fails the test. DoorOpen is the fact a prerequisite reads; it sits outside the SimpleQuest namespace, like a game's own.
	 */
	FGameplayTag TAG_StepGate_Questline;
	FGameplayTag TAG_StepGate_Gated;
	FGameplayTag TAG_StepGate_Source;
	FGameplayTag TAG_StepGate_DoorOpen;
	FGameplayTag TAG_StepGate_Done;
	FGameplayTag TAG_StepGate_GatedFacts[8];
	FGameplayTag TAG_StepGate_SourceFacts[8];

	const EQuestStateLeaf StepGateStateLeaves[] = { EQuestStateLeaf::Live, EQuestStateLeaf::Started, EQuestStateLeaf::Completed,
		EQuestStateLeaf::PendingGiver, EQuestStateLeaf::Deactivated, EQuestStateLeaf::Blocked, EQuestStateLeaf::Held };

	struct FStepGateTags : FScopedFixtureGameplayTags
	{
		FStepGateTags() : FScopedFixtureGameplayTags(UE_PLUGIN_NAME, UE_MODULE_NAME, {
			{ TAG_StepGate_Questline,      TEXT("SimpleQuest.Questline.StepGateFixture") },
			{ TAG_StepGate_Gated,          TEXT("SimpleQuest.Questline.StepGateFixture.Gated") },
			{ TAG_StepGate_Source,         TEXT("SimpleQuest.Questline.StepGateFixture.Source") },
			{ TAG_StepGate_DoorOpen,       TEXT("StepGateFixture.DoorOpen") },
			{ TAG_StepGate_Done,           TEXT("SimpleQuest.Outcome.StepGateFixture.Done") },
			{ TAG_StepGate_GatedFacts[0],  TEXT("SimpleQuest.State.StepGateFixture.Gated.Live") },
			{ TAG_StepGate_GatedFacts[1],  TEXT("SimpleQuest.State.StepGateFixture.Gated.Started") },
			{ TAG_StepGate_GatedFacts[2],  TEXT("SimpleQuest.State.StepGateFixture.Gated.Completed") },
			{ TAG_StepGate_GatedFacts[3],  TEXT("SimpleQuest.State.StepGateFixture.Gated.PendingGiver") },
			{ TAG_StepGate_GatedFacts[4],  TEXT("SimpleQuest.State.StepGateFixture.Gated.Deactivated") },
			{ TAG_StepGate_GatedFacts[5],  TEXT("SimpleQuest.State.StepGateFixture.Gated.Blocked") },
			{ TAG_StepGate_GatedFacts[6],  TEXT("SimpleQuest.State.StepGateFixture.Gated.Held") },
			{ TAG_StepGate_GatedFacts[7],  TEXT("SimpleQuest.State.StepGateFixture.Gated.Path.StepGateFixture.Done") },
			{ TAG_StepGate_SourceFacts[0], TEXT("SimpleQuest.State.StepGateFixture.Source.Live") },
			{ TAG_StepGate_SourceFacts[1], TEXT("SimpleQuest.State.StepGateFixture.Source.Started") },
			{ TAG_StepGate_SourceFacts[2], TEXT("SimpleQuest.State.StepGateFixture.Source.Completed") },
			{ TAG_StepGate_SourceFacts[3], TEXT("SimpleQuest.State.StepGateFixture.Source.PendingGiver") },
			{ TAG_StepGate_SourceFacts[4], TEXT("SimpleQuest.State.StepGateFixture.Source.Deactivated") },
			{ TAG_StepGate_SourceFacts[5], TEXT("SimpleQuest.State.StepGateFixture.Source.Blocked") },
			{ TAG_StepGate_SourceFacts[6], TEXT("SimpleQuest.State.StepGateFixture.Source.Held") },
			{ TAG_StepGate_SourceFacts[7], TEXT("SimpleQuest.State.StepGateFixture.Source.Path.StepGateFixture.Done") } })
		{
		}
	};

	/**
	 * A real game instance from the engine's own test world, so every subsystem lookup - the bus, world state, quest state -
	 * resolves the way it does in a game, and a fact or a request published here reaches the manager the way it would there.
	 * The questline holds two Steps built in code: Gated, whose prerequisites and gate setting each test sets, and Source,
	 * which Gated can depend on. Both run UQuestStepGateTestObjective.
	 *
	 * Known limit: the test world is never ticked, so nothing scheduled for a later frame runs. World timers never fire, and a
	 * completed objective stays with its Step, where in a game it is released at the end of the frame. Members are destroyed in
	 * reverse order: the world and its subsystems first, the fixture tags last.
	 */
	struct FFixture
	{
		FStepGateTags Tags;
		TStrongObjectPtr<UQuestlineGraph> Graph;
		TStrongObjectPtr<UQuestStepGateTestListener> Listener;
		FTestWorldWrapper World;

		UQuestManagerSubsystem* Manager = nullptr;
		UWorldStateSubsystem* WorldState = nullptr;
		UQuestStateSubsystem* QuestState = nullptr;
		USignalSubsystem* Signals = nullptr;
		UQuestStep* Gated = nullptr;
		UQuestStep* Source = nullptr;

		/** Brings up the game instance, checks the fixture tags resolve, and builds the two Steps. Register() comes later. */
		bool Build(FAutomationTestBase& Test)
		{
			if (!World.CreateTestWorld(EWorldType::Game))
			{
				World.ForwardErrorMessages(&Test);
				return false;
			}
			UGameInstance* GameInstance = World.GetTestWorld()->GetGameInstance();
			if (!Test.TestNotNull(TEXT("the test world's game instance"), GameInstance)) return false;
			Manager    = GameInstance->GetSubsystem<UQuestManagerSubsystem>();
			WorldState = GameInstance->GetSubsystem<UWorldStateSubsystem>();
			QuestState = GameInstance->GetSubsystem<UQuestStateSubsystem>();
			Signals    = GameInstance->GetSubsystem<USignalSubsystem>();
			if (!Test.TestNotNull(TEXT("the test world's quest manager"), Manager)
				|| !Test.TestNotNull(TEXT("the test world's world state"), WorldState)
				|| !Test.TestNotNull(TEXT("the test world's quest state"), QuestState)
				|| !Test.TestNotNull(TEXT("the test world's signal bus"), Signals))
			{
				return false;
			}
			UE_LOG(LogSimpleQuestActivation, Log, TEXT("StepGate fixture: game instance '%s', quest manager '%s'"),
				*GameInstance->GetName(), *Manager->GetClass()->GetName());

			// Detector check: every fact the run writes must resolve, or a write is dropped and a test can pass on nothing.
			for (const FGameplayTag StepTag : { TAG_StepGate_Gated, TAG_StepGate_Source })
			{
				for (const EQuestStateLeaf Leaf : StepGateStateLeaves)
				{
					if (!FQuestTagComposer::ResolveStateFactTag(StepTag, Leaf).IsValid())
					{
						Test.AddError(FString::Printf(TEXT("fixture: '%s' has no registered State fact for leaf %d; the tag names in ")
							TEXT("FStepGateTags no longer match FQuestTagComposer::MakeStateFact"), *StepTag.ToString(), static_cast<int32>(Leaf)));
						return false;
					}
				}
				if (!FQuestTagComposer::ResolvePathFactTag(StepTag, TAG_StepGate_Done.GetTagName()).IsValid())
				{
					Test.AddError(FString::Printf(TEXT("fixture: '%s' has no registered path fact for '%s'; the tag names in FStepGateTags ")
						TEXT("no longer match FQuestTagComposer::MakeNodePathFact"), *StepTag.ToString(), *TAG_StepGate_Done.ToString()));
					return false;
				}
			}

			Graph.Reset(NewObject<UQuestlineGraph>(GetTransientPackage()));
			FQuestStepGateTestAccess::SetIdentity(Graph.Get(), TAG_StepGate_Questline);
			Gated  = AddStep(TAG_StepGate_Gated);
			Source = AddStep(TAG_StepGate_Source);

			Listener.Reset(NewObject<UQuestStepGateTestListener>());
			Signals->SubscribeMessage<FQuestProgressRefusedEvent>(TAG_StepGate_Gated, Listener.Get(), &UQuestStepGateTestListener::OnProgressRefused);
			Signals->SubscribeMessage<FQuestUnblockedEvent>(TAG_StepGate_Gated, Listener.Get(), &UQuestStepGateTestListener::OnUnblocked);
			Signals->SubscribeMessage<FQuestEndedEvent>(TAG_StepGate_Gated, Listener.Get(), &UQuestStepGateTestListener::OnEnded);
			return true;
		}

		UQuestStep* AddStep(const FGameplayTag StepTag)
		{
			UQuestStep* Step = NewObject<UQuestStep>(Graph.Get());
			FQuestStepGateTestAccess::SetObjectiveClass(Step, UQuestStepGateTestObjective::StaticClass());
			FQuestStepGateTestAccess::AddNode(Graph.Get(), StepTag, Step);
			return Step;
		}

		/** Registers the questline as a loaded one is registered. Set prerequisites and gate settings before this. */
		void Register() { FQuestStepGateTestAccess::Register(Manager, Graph.Get()); }

		/** Brings the questline back as a save load does, in place of Register(). Put the saved facts in world state first. */
		void Restore() { FQuestStepGateTestAccess::Restore(Manager, Graph.Get()); }

		/** Also records what happens to Gated from its offer to its start. Not in Build, which would change the other tests' sequences. */
		void ListenToTheOffer()
		{
			UQuestStepGateTestListener* Hears = Listener.Get();
			Signals->SubscribeMessage<FQuestActivatedEvent>(TAG_StepGate_Gated, Hears, &UQuestStepGateTestListener::OnActivated);
			Signals->SubscribeMessage<FQuestActivationFailedEvent>(TAG_StepGate_Gated, Hears, &UQuestStepGateTestListener::OnActivationFailed);
			Signals->SubscribeMessage<FQuestEnabledEvent>(TAG_StepGate_Gated, Hears, &UQuestStepGateTestListener::OnEnabled);
			Signals->SubscribeMessage<FQuestDisabledEvent>(TAG_StepGate_Gated, Hears, &UQuestStepGateTestListener::OnDisabled);
			Signals->SubscribeMessage<FQuestGiveBlockedEvent>(TAG_StepGate_Gated, Hears, &UQuestStepGateTestListener::OnGiveBlocked);
			Signals->SubscribeMessage<FQuestStartedEvent>(TAG_StepGate_Gated, Hears, &UQuestStepGateTestListener::OnStarted);
			Signals->SubscribeMessage<FQuestBlockedEvent>(TAG_StepGate_Gated, Hears, &UQuestStepGateTestListener::OnBlocked);
		}

		/** Also records Gated's prerequisites being met or no longer met. A test that wants it asks, for the same reason. */
		void ListenToPrerequisites()
		{
			Signals->SubscribeMessage<FQuestPrereqStatusFlippedEvent>(TAG_StepGate_Gated, Listener.Get(),
				&UQuestStepGateTestListener::OnPrereqStatusFlipped);
		}

		/** Also records Gated's progress, and which Trigger component each PROGRESS credits. A test that wants it asks. */
		void ListenToProgress()
		{
			Signals->SubscribeMessage<FQuestProgressEvent>(TAG_StepGate_Gated, Listener.Get(), &UQuestStepGateTestListener::OnProgress);
		}

		/** Starts a Step the way Activate Quest does - a request on the bus - and checks it went Live. */
		bool StartLive(FAutomationTestBase& Test, const UQuestStep* Step)
		{
			const FGameplayTag StepTag = Step->GetContextualTag();
			RequestActivation(StepTag);
			// A precondition, not a claim under test: every later "it didn't complete" would also pass for a Step that never ran.
			return Test.TestTrue(*FString::Printf(TEXT("'%s' went Live when started"), *StepTag.ToString()), IsLive(StepTag));
		}

		/** Starts a Step through a Giver: registers one, starts the Step (it waits for the Giver), gives it, checks it runs. */
		bool StartGiven(FAutomationTestBase& Test, const UQuestStep* Step)
		{
			const FGameplayTag StepTag = Step->GetContextualTag();
			Signals->PublishMessage(Tag_Channel_QuestGiverRegistered, FQuestGiverRegisteredEvent(StepTag));
			RequestActivation(StepTag);
			if (!Test.TestTrue(*FString::Printf(TEXT("'%s' waits for its Giver once started"), *StepTag.ToString()),
				FQuestLifecycleQuery::IsPendingGiver(WorldState, StepTag)))
			{
				return false;
			}
			Signals->PublishMessage(Tag_Channel_QuestGiven, FQuestGivenEvent(StepTag));
			return Test.TestTrue(*FString::Printf(TEXT("'%s' went Live when given"), *StepTag.ToString()), IsLive(StepTag))
				&& Test.TestTrue(*FString::Printf(TEXT("'%s' counts as given"), *StepTag.ToString()), Step->IsGiverGated());
		}

		bool IsLive(const FGameplayTag Tag) const         { return FQuestLifecycleQuery::IsLive(WorldState, Tag); }
		bool IsPendingGiver(const FGameplayTag Tag) const { return FQuestLifecycleQuery::IsPendingGiver(WorldState, Tag); }
		bool IsCompleted(const FGameplayTag Tag) const    { return FQuestLifecycleQuery::IsCompleted(WorldState, Tag); }
		bool IsBlocked(const FGameplayTag Tag) const      { return FQuestLifecycleQuery::IsBlocked(WorldState, Tag); }
		bool IsHolding(const FGameplayTag Tag) const      { return FQuestStepGateTestAccess::IsHoldingCompletion(Manager, Tag); }

		/** The phase read a UI or a late subscriber gets: would a give succeed now? */
		bool IsEnabled(const FGameplayTag Tag) const      { return FQuestLifecycleQuery::GetPhase(WorldState, QuestState, Tag).bEnabled; }

		/** Registers a Giver for a Step and starts the Step, which puts it up for that Giver. */
		void Offer(const FGameplayTag Tag)
		{
			Signals->PublishMessage(Tag_Channel_QuestGiverRegistered, FQuestGiverRegisteredEvent(Tag));
			RequestActivation(Tag);
		}
		void Give(const FGameplayTag Tag) { Signals->PublishMessage(Tag_Channel_QuestGiven, FQuestGivenEvent(Tag)); }

		UQuestStepGateTestObjective* ObjectiveOf(const UQuestStep* Step) const
		{
			return Cast<UQuestStepGateTestObjective>(Step->GetLiveObjective());
		}
		UQuestStepGateTestCounter* CounterOf(const UQuestStep* Step) const
		{
			return Cast<UQuestStepGateTestCounter>(Step->GetLiveObjective());
		}

		/** Gives Gated a counting objective that needs this many units, registers the questline, and starts Gated. Null if that failed. */
		UQuestStepGateTestCounter* StartCounter(FAutomationTestBase& Test, const int32 UnitsNeeded)
		{
			FQuestStepGateTestAccess::SetObjectiveClass(Gated, UQuestStepGateTestCounter::StaticClass());
			FQuestStepGateTestAccess::SetNumberOfElements(Gated, UnitsNeeded);
			Register();
			if (!StartLive(Test, Gated)) return nullptr;
			UQuestStepGateTestCounter* Counter = CounterOf(Gated);
			if (Test.TestNotNull(TEXT("Gated's live counter"), Counter)) { Counter->DoneTag = TAG_StepGate_Done; }
			return Counter;
		}

		void RequestActivation(const FGameplayTag Tag)
		{
			Signals->PublishMessage(Tag_Channel_QuestActivationRequest, FQuestActivationRequestEvent(Tag, FQuestObjectiveActivationParams()));
		}
		void FireTrigger(const FGameplayTag Tag) { Signals->PublishMessage(Tag, FQuestTriggerFiredEvent(nullptr)); }
		void Block(const FGameplayTag Tag)
		{
			Signals->PublishMessage(Tag_Channel_QuestBlockRequest, FQuestBlockRequestEvent(Tag, EDeactivationSource::External));
		}
		void ClearBlock(const FGameplayTag Tag)
		{
			Signals->PublishMessage(Tag_Channel_QuestClearBlockRequest, FQuestClearBlockRequestEvent(Tag, EDeactivationSource::External));
		}
		void Deactivate(const FGameplayTag Tag)
		{
			Signals->PublishMessage(Tag_Channel_QuestDeactivateRequest, FQuestDeactivateRequestEvent(Tag, EDeactivationSource::External));
		}

		/** Completes a Step's objective on its own, as one that takes no input from a Trigger component does. */
		bool CompleteObjective(FAutomationTestBase& Test, const UQuestStep* Step)
		{
			UQuestStepGateTestObjective* Objective = ObjectiveOf(Step);
			if (!Test.TestNotNull(TEXT("the Step's live test objective"), Objective)) return false;
			Objective->CompleteNow(TAG_StepGate_Done);
			return true;
		}
	};
}

/**
 * A Step's completion waits for its prerequisites under either gate setting. The objective completes on its own, never through
 * a Trigger component - the case Gate Progression used to let through, because its only check was on trigger fires.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_CompletionWaitsUnderEitherSetting,
	"SimpleQuest.StepGate.CompletionWaitsForPrerequisitesUnderEitherSetting", QuestStepGateTest::Flags)
bool FQuestStepGate_CompletionWaitsUnderEitherSetting::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	for (const EPrerequisiteGateMode Mode : { EPrerequisiteGateMode::GatesProgression, EPrerequisiteGateMode::GatesCompletion })
	{
		const FString Setting = StaticEnum<EPrerequisiteGateMode>()->GetNameStringByValue(static_cast<int64>(Mode));
		const auto Label = [&Setting](const TCHAR* Claim) { return FString::Printf(TEXT("%s: %s"), *Setting, Claim); };

		FFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::SetGateMode(F.Gated, Mode);
		FQuestStepGateTestAccess::Prerequisites(F.Gated).AddFactLeaf(TAG_StepGate_DoorOpen);
		F.Register();
		if (!F.StartLive(*this, F.Gated) || !F.CompleteObjective(*this, F.Gated)) return false;

		TestFalse(*Label(TEXT("Gated completed while its prerequisite was unmet")), F.IsCompleted(TAG_StepGate_Gated));
		TestTrue(*Label(TEXT("the manager holds Gated's completion")), F.IsHolding(TAG_StepGate_Gated));
		TestEqual(*Label(TEXT("COMPLETED events for Gated while its prerequisite was unmet")), F.Listener->Count(TEXT("Ended")), 0);

		F.WorldState->AddFact(TAG_StepGate_DoorOpen);
		TestTrue(*Label(TEXT("Gated completed once its prerequisite held")), F.IsCompleted(TAG_StepGate_Gated));
		TestEqual(*Label(TEXT("COMPLETED events for Gated")), F.Listener->Count(TEXT("Ended")), 1);
	}
	return true;
}

/**
 * A given Step keeps gating after the give. The give checked its prerequisites once; when they stop holding while it runs,
 * Gate Progression refuses its Trigger component fires again, exactly as it would for a Step no Giver offered.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_GivenStepRefusesFires,
	"SimpleQuest.StepGate.GivenStepRefusesFiresAfterPrerequisitesLapse", QuestStepGateTest::Flags)
bool FQuestStepGate_GivenStepRefusesFires::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FFixture F;
	if (!F.Build(*this)) return false;
	FQuestStepGateTestAccess::SetGateMode(F.Gated, EPrerequisiteGateMode::GatesProgression);
	FQuestStepGateTestAccess::Prerequisites(F.Gated).AddFactLeaf(TAG_StepGate_DoorOpen);
	F.Register();
	F.WorldState->AddFact(TAG_StepGate_DoorOpen);   // met, so the give is accepted
	if (!F.StartGiven(*this, F.Gated)) return false;
	UQuestStepGateTestObjective* Objective = F.ObjectiveOf(F.Gated);
	if (!TestNotNull(TEXT("Gated's live test objective"), Objective)) return false;

	F.WorldState->RemoveFact(TAG_StepGate_DoorOpen);
	F.FireTrigger(TAG_StepGate_Gated);
	TestEqual(TEXT("trigger fires that reached Gated's objective after its prerequisite lapsed"), Objective->FiresReceived, 0);
	TestEqual(TEXT("Progress Refused events for Gated naming an unmet prerequisite"),
		F.Listener->RefusalsFor(EQuestActivationBlocker::PrereqUnmet), 1);

	F.WorldState->AddFact(TAG_StepGate_DoorOpen);
	const int32 FiresBeforeRetry = Objective->FiresReceived;
	F.FireTrigger(TAG_StepGate_Gated);
	TestEqual(TEXT("trigger fires that reached Gated's objective once its prerequisite held again"),
		Objective->FiresReceived - FiresBeforeRetry, 1);
	return true;
}

/** The same for completion: a given Step whose prerequisites lapse holds what its objective completes on its own. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_GivenStepCompletionWaits,
	"SimpleQuest.StepGate.GivenStepCompletionWaitsAfterPrerequisitesLapse", QuestStepGateTest::Flags)
bool FQuestStepGate_GivenStepCompletionWaits::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FFixture F;
	if (!F.Build(*this)) return false;
	FQuestStepGateTestAccess::SetGateMode(F.Gated, EPrerequisiteGateMode::GatesCompletion);
	FQuestStepGateTestAccess::Prerequisites(F.Gated).AddFactLeaf(TAG_StepGate_DoorOpen);
	F.Register();
	F.WorldState->AddFact(TAG_StepGate_DoorOpen);
	if (!F.StartGiven(*this, F.Gated)) return false;

	F.WorldState->RemoveFact(TAG_StepGate_DoorOpen);
	if (!F.CompleteObjective(*this, F.Gated)) return false;
	TestFalse(TEXT("Gated completed after its prerequisite lapsed"), F.IsCompleted(TAG_StepGate_Gated));
	TestTrue(TEXT("the manager holds Gated's completion"), F.IsHolding(TAG_StepGate_Gated));

	F.WorldState->AddFact(TAG_StepGate_DoorOpen);
	TestTrue(TEXT("Gated completed once its prerequisite held again"), F.IsCompleted(TAG_StepGate_Gated));
	return true;
}

/**
 * A completion held on another Step's outcome waits for that Step's hold too. Source completing meets the prerequisite, but a
 * hold on Source pauses what flows out of it, so the prerequisite reads as held, not met. Releasing the hold is what lets
 * Gated complete - no other event is coming to wake it.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_HeldSourceKeepsCompletionWaiting,
	"SimpleQuest.StepGate.HeldSourceKeepsTheCompletionWaiting", QuestStepGateTest::Flags)
bool FQuestStepGate_HeldSourceKeepsCompletionWaiting::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FFixture F;
	if (!F.Build(*this)) return false;
	FQuestStepGateTestAccess::Prerequisites(F.Gated).AddPathLeaf(TAG_StepGate_Source.GetTagName(), TAG_StepGate_Done.GetTagName());
	F.Register();
	if (!F.StartLive(*this, F.Gated) || !F.StartLive(*this, F.Source)) return false;
	if (!F.CompleteObjective(*this, F.Gated)) return false;
	if (!TestTrue(TEXT("the manager holds Gated's completion before Source completes"), F.IsHolding(TAG_StepGate_Gated))) return false;

	const FQuestAdvancementHold Hold = FQuestStepGateTestAccess::Hold(F.Manager, TAG_StepGate_Source);
	if (!F.CompleteObjective(*this, F.Source)) return false;
	// A precondition: a hold pauses what flows out of Source, not Source itself.
	if (!TestTrue(TEXT("Source completed while a hold named it"), F.IsCompleted(TAG_StepGate_Source))) return false;
	TestFalse(TEXT("Gated completed while Source was held"), F.IsCompleted(TAG_StepGate_Gated));
	TestTrue(TEXT("the manager holds Gated's completion while Source is held"), F.IsHolding(TAG_StepGate_Gated));

	FQuestStepGateTestAccess::Release(F.Manager, Hold);
	TestTrue(TEXT("Gated completed once the hold on Source was released"), F.IsCompleted(TAG_StepGate_Gated));
	return true;
}

/**
 * A held completion that something else ended never fires. TryFireAllDeferredCompletions walks a snapshot of the held Steps,
 * and one Step's chain can deactivate another partway through the walk; the walk still reaches it. This asks for the dropped
 * Step's completion directly, which is what the walk does.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_DroppedCompletionNeverFires,
	"SimpleQuest.StepGate.DroppedCompletionNeverFires", QuestStepGateTest::Flags)
bool FQuestStepGate_DroppedCompletionNeverFires::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FFixture F;
	if (!F.Build(*this)) return false;
	FQuestStepGateTestAccess::Prerequisites(F.Gated).AddFactLeaf(TAG_StepGate_DoorOpen);
	F.Register();
	if (!F.StartLive(*this, F.Gated) || !F.CompleteObjective(*this, F.Gated)) return false;
	if (!TestTrue(TEXT("the manager holds Gated's completion"), F.IsHolding(TAG_StepGate_Gated))) return false;

	F.Deactivate(TAG_StepGate_Gated);
	TestFalse(TEXT("the manager holds Gated's completion after Gated was deactivated"), F.IsHolding(TAG_StepGate_Gated));

	F.WorldState->AddFact(TAG_StepGate_DoorOpen);
	FQuestStepGateTestAccess::TryFireHeldCompletion(F.Manager, TAG_StepGate_Gated);
	TestFalse(TEXT("Gated completed after its held completion was dropped"), F.IsCompleted(TAG_StepGate_Gated));
	TestEqual(TEXT("COMPLETED events for Gated"), F.Listener->Count(TEXT("Ended")), 0);
	return true;
}

/**
 * Blocked means no progress at all. A Blocked Step refuses its Trigger component fires, and it refuses to complete when its
 * objective finishes on its own. Neither is saved for later: clearing the block replays nothing. The objective is still running,
 * so the next time it finishes, the Step completes.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_BlockedStepCompletesOnlyAfterClear,
	"SimpleQuest.StepGate.BlockedStepCompletesOnlyAfterClear", QuestStepGateTest::Flags)
bool FQuestStepGate_BlockedStepCompletesOnlyAfterClear::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FFixture F;
	if (!F.Build(*this)) return false;
	F.Register();
	if (!F.StartLive(*this, F.Gated)) return false;
	F.Block(TAG_StepGate_Gated);
	if (!TestTrue(TEXT("Gated is Blocked"), F.IsBlocked(TAG_StepGate_Gated))) return false;

	F.FireTrigger(TAG_StepGate_Gated);
	UQuestStepGateTestObjective* Objective = F.ObjectiveOf(F.Gated);
	if (!TestNotNull(TEXT("Gated's live test objective"), Objective)) return false;
	TestEqual(TEXT("trigger fires that reached Gated's objective while it was Blocked"), Objective->FiresReceived, 0);
	const int32 RefusalsAfterTheFire = F.Listener->RefusalsFor(EQuestActivationBlocker::Blocked);
	TestEqual(TEXT("Progress Refused events naming Blocked for the trigger fire"), RefusalsAfterTheFire, 1);

	if (!F.CompleteObjective(*this, F.Gated)) return false;
	TestFalse(TEXT("Gated completed while Blocked"), F.IsCompleted(TAG_StepGate_Gated));
	TestFalse(TEXT("the manager holds the refused completion"), F.IsHolding(TAG_StepGate_Gated));
	TestEqual(TEXT("Progress Refused events naming Blocked for the completion"),
		F.Listener->RefusalsFor(EQuestActivationBlocker::Blocked) - RefusalsAfterTheFire, 1);
	TestTrue(TEXT("Gated is Live while Blocked"), F.IsLive(TAG_StepGate_Gated));

	F.ClearBlock(TAG_StepGate_Gated);
	TestFalse(TEXT("clearing the block completed Gated"), F.IsCompleted(TAG_StepGate_Gated));
	if (!F.CompleteObjective(*this, F.Gated)) return false;
	TestTrue(TEXT("Gated completed when its objective finished again after the clear"), F.IsCompleted(TAG_StepGate_Gated));
	TestEqual(TEXT("the events Gated's subscribers heard, in order"), F.Listener->SequenceText(),
		FString(TEXT("ProgressRefused, ProgressRefused, Unblocked, Ended")));
	return true;
}

/** An objective's own input, sent through Request Progress, gets the same answer from the Step as a Trigger component's fire. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_OwnInputMeetsTheSameGate,
	"SimpleQuest.StepGate.OwnInputMeetsTheSameGateAsATriggerFire", QuestStepGateTest::Flags)
bool FQuestStepGate_OwnInputMeetsTheSameGate::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	using EMode = EPrerequisiteGateMode;
	using EReason = EQuestActivationBlocker;
	struct FGateCase
	{
		const TCHAR* Name;
		EMode Mode;
		bool bDoorOpen;
		bool bBlocked;
		bool bPasses;
		EReason Refusal;   // read only when bPasses is false
	};
	const FGateCase Cases[] = {
		{ TEXT("Blocked"),                                   EMode::GatesCompletion,  true,  true,  false, EReason::Blocked },
		{ TEXT("prerequisite unmet under Gate Progression"), EMode::GatesProgression, false, false, false, EReason::PrereqUnmet },
		{ TEXT("prerequisite unmet under Gate Completion"),  EMode::GatesCompletion,  false, false, true,  EReason::PrereqUnmet },
		{ TEXT("nothing in the way"),                        EMode::GatesProgression, true,  false, true,  EReason::PrereqUnmet },
	};

	for (const FGateCase& Case : Cases)
	{
		FFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::SetGateMode(F.Gated, Case.Mode);
		FQuestStepGateTestAccess::Prerequisites(F.Gated).AddFactLeaf(TAG_StepGate_DoorOpen);
		F.Register();
		if (Case.bDoorOpen) { F.WorldState->AddFact(TAG_StepGate_DoorOpen); }
		if (!F.StartLive(*this, F.Gated)) return false;
		UQuestStepGateTestObjective* Objective = F.ObjectiveOf(F.Gated);
		if (!TestNotNull(TEXT("Gated's live test objective"), Objective)) return false;
		if (Case.bBlocked) { F.Block(TAG_StepGate_Gated); }
		if (!TestTrue(TEXT("Gated is Blocked only when the case says so"), F.IsBlocked(TAG_StepGate_Gated) == Case.bBlocked)) return false;

		const auto CheckOneUnit = [&](const TCHAR* Source, TFunctionRef<void()> Send)
		{
			const auto Refusals = [&]() { return Case.bPasses ? F.Listener->RefusalReasons.Num() : F.Listener->RefusalsFor(Case.Refusal); };
			const int32 ReceivedBefore = Objective->FiresReceived;
			const int32 RefusedBefore = Refusals();
			Send();
			TestEqual(*FString::Printf(TEXT("%s, %s: units that reached the objective"), Case.Name, Source),
				Objective->FiresReceived - ReceivedBefore, Case.bPasses ? 1 : 0);
			TestEqual(*FString::Printf(TEXT("%s, %s: Progress Refused events"), Case.Name, Source),
				Refusals() - RefusedBefore, Case.bPasses ? 0 : 1);
		};

		CheckOneUnit(TEXT("trigger fire"), [&F]() { F.FireTrigger(TAG_StepGate_Gated); });
		bool bWentThrough = false;
		CheckOneUnit(TEXT("own input"), [Objective, &bWentThrough]() { bWentThrough = Objective->RequestNow(); });
		TestTrue(*FString::Printf(TEXT("%s: Request Progress returns whether the unit went through"), Case.Name), bWentThrough == Case.bPasses);
	}
	return true;
}

/** A Blocked Step publishes no PROGRESS. What its objective reports is refused before any subscriber hears it. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_BlockRefusesAProgressReport,
	"SimpleQuest.StepGate.BlockRefusesAProgressReport", QuestStepGateTest::Flags)
bool FQuestStepGate_BlockRefusesAProgressReport::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FFixture F;
	if (!F.Build(*this)) return false;
	F.Register();
	F.ListenToProgress();
	if (!F.StartLive(*this, F.Gated)) return false;
	UQuestStepGateTestObjective* Objective = F.ObjectiveOf(F.Gated);
	if (!TestNotNull(TEXT("Gated's live test objective"), Objective)) return false;

	Objective->ReportNow();
	F.Block(TAG_StepGate_Gated);
	if (!TestTrue(TEXT("Gated is Blocked"), F.IsBlocked(TAG_StepGate_Gated))) return false;
	Objective->ReportNow();
	F.ClearBlock(TAG_StepGate_Gated);
	Objective->ReportNow();

	TestEqual(TEXT("Progress Refused events naming Blocked"), F.Listener->RefusalsFor(EQuestActivationBlocker::Blocked), 1);
	TestEqual(TEXT("the events Gated's subscribers heard, in order"), F.Listener->SequenceText(),
		FString(TEXT("Progress, ProgressRefused, Unblocked, Progress")));
	return true;
}

/** A refused unit leaves the shipped counter where it was, even when the objective calls Add Progress without asking first. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_RefusedUnitLeavesTheCount,
	"SimpleQuest.StepGate.RefusedUnitLeavesTheCount", QuestStepGateTest::Flags)
bool FQuestStepGate_RefusedUnitLeavesTheCount::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	{
		FFixture F;
		if (!F.Build(*this)) return false;
		UQuestStepGateTestCounter* Counter = F.StartCounter(*this, 3);
		if (!Counter) return false;
		Counter->CountNow();
		if (!TestEqual(TEXT("Blocked: the count before the block"), Counter->GetCurrentElements(), 1)) return false;

		F.Block(TAG_StepGate_Gated);
		Counter->CountNow();
		TestEqual(TEXT("Blocked: the count after Add Progress"), Counter->GetCurrentElements(), 1);
		Counter->SetCurrentElements(2);
		TestEqual(TEXT("Blocked: the count after Set Current Elements"), Counter->GetCurrentElements(), 1);
		TestEqual(TEXT("Blocked: Progress Refused events naming it"), F.Listener->RefusalsFor(EQuestActivationBlocker::Blocked), 2);

		F.ClearBlock(TAG_StepGate_Gated);
		Counter->CountNow();
		TestEqual(TEXT("Blocked: the count after Add Progress once the block is cleared"), Counter->GetCurrentElements(), 2);
	}
	{
		FFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::SetGateMode(F.Gated, EPrerequisiteGateMode::GatesProgression);
		FQuestStepGateTestAccess::Prerequisites(F.Gated).AddFactLeaf(TAG_StepGate_DoorOpen);
		UQuestStepGateTestCounter* Counter = F.StartCounter(*this, 3);
		if (!Counter) return false;
		Counter->CountNow();
		TestEqual(TEXT("prerequisite unmet under Gate Progression: the count after Add Progress"), Counter->GetCurrentElements(), 0);
		TestEqual(TEXT("prerequisite unmet under Gate Progression: Progress Refused events naming it"),
			F.Listener->RefusalsFor(EQuestActivationBlocker::PrereqUnmet), 1);
	}
	return true;
}

/**
 * A block can land in the middle of a unit: PROGRESS goes out before the completion, and a subscriber can block the Step from
 * inside it. The completion is refused, and the objective has to be able to finish later, or the Step could never complete.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_BlockDuringTheLastUnit,
	"SimpleQuest.StepGate.BlockDuringTheLastUnitLeavesTheStepCompletable", QuestStepGateTest::Flags)
bool FQuestStepGate_BlockDuringTheLastUnit::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FFixture F;
	if (!F.Build(*this)) return false;
	F.ListenToProgress();
	UQuestStepGateTestCounter* Counter = F.StartCounter(*this, 1);
	if (!Counter) return false;

	F.Listener->AnswerProgress = [&F]() { F.Block(TAG_StepGate_Gated); };
	TestFalse(TEXT("Add Progress says the objective completed when the block landed first"), Counter->CountNow());
	F.Listener->AnswerProgress = nullptr;
	if (!TestTrue(TEXT("Gated is Blocked"), F.IsBlocked(TAG_StepGate_Gated))) return false;
	TestFalse(TEXT("Gated completed while Blocked"), F.IsCompleted(TAG_StepGate_Gated));

	F.ClearBlock(TAG_StepGate_Gated);
	TestFalse(TEXT("clearing the block completed Gated"), F.IsCompleted(TAG_StepGate_Gated));
	if (!TestNotNull(TEXT("Gated's live counter after the refused completion"), F.CounterOf(F.Gated))) return false;
	TestTrue(TEXT("Add Progress says the objective completed on the next unit"), Counter->CountNow());
	TestTrue(TEXT("Gated completed on the next unit"), F.IsCompleted(TAG_StepGate_Gated));
	TestEqual(TEXT("the events Gated's subscribers heard, in order"), F.Listener->SequenceText(),
		FString(TEXT("Progress, ProgressRefused, Unblocked, Progress, Ended")));
	return true;
}

/**
 * A Trigger component hears back about its own fires. Progress the objective makes on its own input isn't credited to whichever
 * component fired last, even when the objective passes along a context it saved from that fire.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_OwnInputCreditsNoTrigger,
	"SimpleQuest.StepGate.OwnInputCreditsNoTrigger", QuestStepGateTest::Flags)
bool FQuestStepGate_OwnInputCreditsNoTrigger::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FFixture F;
	if (!F.Build(*this)) return false;
	F.ListenToProgress();
	UQuestStepGateTestCounter* Counter = F.StartCounter(*this, 5);
	if (!Counter) return false;

	UQuestTriggerComponent* Trigger = NewObject<UQuestTriggerComponent>(GetTransientPackage());
	F.Signals->PublishMessage(TAG_StepGate_Gated, FQuestTriggerFiredEvent(nullptr, nullptr, FInstancedStruct(), Trigger));
	FQuestObjectiveTriggerContext SavedFromTheFire;
	SavedFromTheFire.OriginatingTriggerComponent = Trigger;
	Counter->RequestNow(SavedFromTheFire);

	if (!TestEqual(TEXT("Progress events for Gated"), F.Listener->ProgressTriggers.Num(), 2)) return false;
	TestTrue(TEXT("the trigger fire's progress credits the component that fired"), F.Listener->ProgressTriggers[0].Get() == Trigger);
	TestNull(TEXT("the component credited with the objective's own progress"), F.Listener->ProgressTriggers[1].Get());
	return true;
}

/** A completion held by both a block and a prerequisite waits for both, whichever clears first. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_BlockAndPrerequisitesMustBothClear,
	"SimpleQuest.StepGate.BlockAndPrerequisitesMustBothClear", QuestStepGateTest::Flags)
bool FQuestStepGate_BlockAndPrerequisitesMustBothClear::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	// Both orders start the same: a completion held on an unmet prerequisite, then the Step is Blocked on top of it.
	const auto HoldThenBlock = [this](FFixture& F) -> bool
	{
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::Prerequisites(F.Gated).AddFactLeaf(TAG_StepGate_DoorOpen);
		F.Register();
		if (!F.StartLive(*this, F.Gated) || !F.CompleteObjective(*this, F.Gated)) return false;
		if (!TestTrue(TEXT("the manager holds Gated's completion before the block"), F.IsHolding(TAG_StepGate_Gated))) return false;
		F.Block(TAG_StepGate_Gated);
		return TestTrue(TEXT("Gated is Blocked"), F.IsBlocked(TAG_StepGate_Gated));
	};

	{
		FFixture F;
		if (!HoldThenBlock(F)) return false;
		F.WorldState->AddFact(TAG_StepGate_DoorOpen);
		TestFalse(TEXT("prerequisite first: Gated completed while still Blocked"), F.IsCompleted(TAG_StepGate_Gated));
		TestTrue(TEXT("prerequisite first: the manager holds Gated's completion"), F.IsHolding(TAG_StepGate_Gated));
		F.ClearBlock(TAG_StepGate_Gated);
		TestTrue(TEXT("prerequisite first: Gated completed once the block was cleared"), F.IsCompleted(TAG_StepGate_Gated));
	}
	{
		FFixture F;
		if (!HoldThenBlock(F)) return false;
		F.ClearBlock(TAG_StepGate_Gated);
		TestFalse(TEXT("block first: Gated completed with its prerequisite unmet"), F.IsCompleted(TAG_StepGate_Gated));
		TestTrue(TEXT("block first: the manager holds Gated's completion"), F.IsHolding(TAG_StepGate_Gated));
		F.WorldState->AddFact(TAG_StepGate_DoorOpen);
		TestTrue(TEXT("block first: Gated completed once its prerequisite held"), F.IsCompleted(TAG_StepGate_Gated));
	}
	return true;
}

/** Under NOT(fact), the fact going away is what meets the prerequisite, so a held completion has to wake on a removal too. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_NotPrerequisiteWakesOnRemoval,
	"SimpleQuest.StepGate.NotPrerequisiteWakesOnFactRemoval", QuestStepGateTest::Flags)
bool FQuestStepGate_NotPrerequisiteWakesOnRemoval::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FFixture F;
	if (!F.Build(*this)) return false;
	FPrerequisiteExpression& Prerequisites = FQuestStepGateTestAccess::Prerequisites(F.Gated);
	const int32 NotIndex = Prerequisites.AddNot();
	Prerequisites.AddCombinatorChild(NotIndex, Prerequisites.AddFactLeaf(TAG_StepGate_DoorOpen));
	Prerequisites.RootIndex = NotIndex;
	F.Register();
	F.WorldState->AddFact(TAG_StepGate_DoorOpen);
	if (!F.StartLive(*this, F.Gated) || !F.CompleteObjective(*this, F.Gated)) return false;
	if (!TestTrue(TEXT("the manager holds Gated's completion while the door is open"), F.IsHolding(TAG_StepGate_Gated))) return false;

	F.WorldState->RemoveFact(TAG_StepGate_DoorOpen);
	TestTrue(TEXT("Gated completed once the door was closed"), F.IsCompleted(TAG_StepGate_Gated));
	return true;
}

/** With no Giver, Block refuses the activation itself. Clearing the block replays nothing; only a fresh start makes the Step Live. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_BlockRefusesActivationWithoutAGiver,
	"SimpleQuest.StepGate.BlockRefusesActivationWithoutAGiver", QuestStepGateTest::Flags)
bool FQuestStepGate_BlockRefusesActivationWithoutAGiver::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FFixture F;
	if (!F.Build(*this)) return false;
	F.Register();
	F.ListenToTheOffer();
	F.Block(TAG_StepGate_Gated);
	if (!TestTrue(TEXT("Gated is Blocked"), F.IsBlocked(TAG_StepGate_Gated))) return false;

	F.RequestActivation(TAG_StepGate_Gated);
	TestEqual(TEXT("Activation Failed events for Gated naming Blocked"), F.Listener->ActivationFailuresFor(EQuestActivationBlocker::Blocked), 1);
	F.ClearBlock(TAG_StepGate_Gated);
	TestFalse(TEXT("clearing the block made Gated Live"), F.IsLive(TAG_StepGate_Gated));

	F.RequestActivation(TAG_StepGate_Gated);
	TestTrue(TEXT("a fresh start after the clear makes Gated Live"), F.IsLive(TAG_StepGate_Gated));
	TestEqual(TEXT("the events Gated's subscribers heard, in order"), F.Listener->SequenceText(),
		FString(TEXT("Blocked, ActivationFailed, Unblocked, Activated, Started")));
	return true;
}

/**
 * With a Giver, Block refuses the give and leaves the offer alone, as an unmet prerequisite does. A Step Blocked before it's
 * offered still waits for its Giver, but isn't Enabled and can't be given. Clearing the block makes it ready, and the refused
 * give stays refused: the player gives again.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_BlockGatesTheGiveNotTheOffer,
	"SimpleQuest.StepGate.BlockGatesTheGiveNotTheOffer", QuestStepGateTest::Flags)
bool FQuestStepGate_BlockGatesTheGiveNotTheOffer::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FFixture F;
	if (!F.Build(*this)) return false;
	F.Register();
	F.ListenToTheOffer();
	F.Block(TAG_StepGate_Gated);
	F.Offer(TAG_StepGate_Gated);
	if (!TestTrue(TEXT("Gated waits for its Giver while Blocked"), F.IsPendingGiver(TAG_StepGate_Gated))) return false;
	TestFalse(TEXT("Gated reads as Enabled while Blocked"), F.IsEnabled(TAG_StepGate_Gated));

	AddExpectedMessagePlain(TEXT("refused - "), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	F.Give(TAG_StepGate_Gated);
	TestEqual(TEXT("Give Blocked events for Gated naming Blocked"), F.Listener->GiveRefusalsFor(EQuestActivationBlocker::Blocked), 1);
	TestTrue(TEXT("Gated still waits for its Giver after the refused give"), F.IsPendingGiver(TAG_StepGate_Gated));

	F.ClearBlock(TAG_StepGate_Gated);
	TestTrue(TEXT("Gated reads as Enabled once the block is cleared"), F.IsEnabled(TAG_StepGate_Gated));
	TestFalse(TEXT("clearing the block replayed the refused give"), F.IsLive(TAG_StepGate_Gated));

	F.Give(TAG_StepGate_Gated);
	TestTrue(TEXT("Gated went Live when given after the clear"), F.IsLive(TAG_StepGate_Gated));
	TestEqual(TEXT("the events Gated's subscribers heard, in order"), F.Listener->SequenceText(),
		FString(TEXT("Blocked, Activated, GiveBlocked, Unblocked, Enabled, Started")));
	return true;
}

/** Blocking a Step that is already offered and Enabled publishes DISABLED and keeps the offer. Clearing it publishes ENABLED again. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_BlockingAnOfferDisablesIt,
	"SimpleQuest.StepGate.BlockingAnOfferDisablesIt", QuestStepGateTest::Flags)
bool FQuestStepGate_BlockingAnOfferDisablesIt::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FFixture F;
	if (!F.Build(*this)) return false;
	F.Register();
	F.ListenToTheOffer();
	F.Offer(TAG_StepGate_Gated);
	if (!TestTrue(TEXT("Gated reads as Enabled once offered"), F.IsEnabled(TAG_StepGate_Gated))) return false;

	F.Block(TAG_StepGate_Gated);
	TestFalse(TEXT("Gated reads as Enabled while Blocked"), F.IsEnabled(TAG_StepGate_Gated));
	TestTrue(TEXT("Gated still waits for its Giver while Blocked"), F.IsPendingGiver(TAG_StepGate_Gated));

	F.ClearBlock(TAG_StepGate_Gated);
	TestTrue(TEXT("Gated reads as Enabled once the block is cleared"), F.IsEnabled(TAG_StepGate_Gated));
	TestEqual(TEXT("the events Gated's subscribers heard, in order"), F.Listener->SequenceText(),
		FString(TEXT("Activated, Enabled, Blocked, Disabled, Unblocked, Enabled")));
	return true;
}

/** An offer held by both a block and a prerequisite is Enabled only when neither is in the way, whichever clears first. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_EnabledWaitsForBlockAndPrerequisites,
	"SimpleQuest.StepGate.EnabledWaitsForBlockAndPrerequisites", QuestStepGateTest::Flags)
bool FQuestStepGate_EnabledWaitsForBlockAndPrerequisites::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FFixture F;
	if (!F.Build(*this)) return false;
	FQuestStepGateTestAccess::Prerequisites(F.Gated).AddFactLeaf(TAG_StepGate_DoorOpen);
	F.Register();
	F.ListenToTheOffer();
	F.Offer(TAG_StepGate_Gated);
	if (!TestTrue(TEXT("Gated waits for its Giver"), F.IsPendingGiver(TAG_StepGate_Gated))) return false;

	F.Block(TAG_StepGate_Gated);
	F.WorldState->AddFact(TAG_StepGate_DoorOpen);
	TestFalse(TEXT("prerequisite first: Gated reads as Enabled while still Blocked"), F.IsEnabled(TAG_StepGate_Gated));
	F.ClearBlock(TAG_StepGate_Gated);
	TestTrue(TEXT("prerequisite first: Gated reads as Enabled once the block is cleared"), F.IsEnabled(TAG_StepGate_Gated));

	F.WorldState->RemoveFact(TAG_StepGate_DoorOpen);
	F.Block(TAG_StepGate_Gated);
	F.ClearBlock(TAG_StepGate_Gated);
	TestFalse(TEXT("block first: Gated reads as Enabled with its prerequisite unmet"), F.IsEnabled(TAG_StepGate_Gated));
	F.WorldState->AddFact(TAG_StepGate_DoorOpen);
	TestTrue(TEXT("block first: Gated reads as Enabled once its prerequisite is met"), F.IsEnabled(TAG_StepGate_Gated));

	TestEqual(TEXT("the events Gated's subscribers heard, in order"), F.Listener->SequenceText(),
		FString(TEXT("Activated, Blocked, Unblocked, Enabled, Disabled, Blocked, Unblocked, Enabled")));
	return true;
}

/** A subscriber can answer ACTIVATED on the spot. ENABLED goes by where that leaves the offer, not by how things stood before it. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_AnswerInsideActivated,
	"SimpleQuest.StepGate.AnswerInsideActivated", QuestStepGateTest::Flags)
bool FQuestStepGate_AnswerInsideActivated::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	{
		FFixture F;
		if (!F.Build(*this)) return false;
		F.Register();
		F.ListenToTheOffer();
		F.Listener->AnswerActivated = [&F]() { F.Block(TAG_StepGate_Gated); };
		F.Offer(TAG_StepGate_Gated);
		if (!TestTrue(TEXT("blocked on ACTIVATED: Gated is Blocked"), F.IsBlocked(TAG_StepGate_Gated))) return false;
		F.ClearBlock(TAG_StepGate_Gated);
		TestEqual(TEXT("blocked on ACTIVATED: the events Gated's subscribers heard, in order"), F.Listener->SequenceText(),
			FString(TEXT("Activated, Blocked, Unblocked, Enabled")));
	}
	{
		FFixture F;
		if (!F.Build(*this)) return false;
		F.Register();
		F.ListenToTheOffer();
		F.Listener->AnswerActivated = [&F]() { F.Give(TAG_StepGate_Gated); };
		F.Offer(TAG_StepGate_Gated);
		if (!TestTrue(TEXT("given on ACTIVATED: Gated went Live"), F.IsLive(TAG_StepGate_Gated))) return false;
		TestEqual(TEXT("given on ACTIVATED: the events Gated's subscribers heard, in order"), F.Listener->SequenceText(),
			FString(TEXT("Activated, Started")));
	}
	return true;
}

/**
 * A save keeps an offered Step's facts, not what the offer is waiting on, so restoring its questline has to work that out again.
 * Each case is set up as a load leaves things: the facts are already in world state when the questline is restored.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_OfferSurvivesALoad,
	"SimpleQuest.StepGate.OfferSurvivesALoad", QuestStepGateTest::Flags)
bool FQuestStepGate_OfferSurvivesALoad::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	{
		FFixture F;
		if (!F.Build(*this)) return false;
		F.WorldState->AddFact(FQuestTagComposer::ResolveStateFactTag(TAG_StepGate_Gated, EQuestStateLeaf::PendingGiver));
		F.WorldState->AddFact(FQuestTagComposer::ResolveStateFactTag(TAG_StepGate_Gated, EQuestStateLeaf::Blocked));
		F.Restore();
		F.ListenToTheOffer();
		F.ClearBlock(TAG_StepGate_Gated);
		TestEqual(TEXT("saved while Blocked: the events Gated's subscribers heard, in order"), F.Listener->SequenceText(),
			FString(TEXT("Unblocked, Enabled")));
	}
	{
		FFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::Prerequisites(F.Gated).AddFactLeaf(TAG_StepGate_DoorOpen);
		F.WorldState->AddFact(FQuestTagComposer::ResolveStateFactTag(TAG_StepGate_Gated, EQuestStateLeaf::PendingGiver));
		F.Restore();
		F.ListenToTheOffer();
		if (!TestFalse(TEXT("saved with a prerequisite unmet: Gated reads as Enabled"), F.IsEnabled(TAG_StepGate_Gated))) return false;

		AddExpectedMessagePlain(TEXT("refused - "), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
		F.Give(TAG_StepGate_Gated);
		TestEqual(TEXT("saved with a prerequisite unmet: Give Blocked events naming it"),
			F.Listener->GiveRefusalsFor(EQuestActivationBlocker::PrereqUnmet), 1);

		// No ACTIVATED in the sequence: the offer was announced before the save, and giving it doesn't announce it again.
		F.WorldState->AddFact(TAG_StepGate_DoorOpen);
		F.Give(TAG_StepGate_Gated);
		TestTrue(TEXT("saved with a prerequisite unmet: Gated went Live when given once it was met"), F.IsLive(TAG_StepGate_Gated));
		TestEqual(TEXT("saved with a prerequisite unmet: the events Gated's subscribers heard, in order"), F.Listener->SequenceText(),
			FString(TEXT("GiveBlocked, Enabled, Started")));
	}
	return true;
}

/**
 * ACTIVATED tells subscribers where a Step's prerequisites stand, and a Step with no Giver starts whatever they say. One that
 * starts with a prerequisite unmet has to say so, to whoever hears it live and to whoever subscribes later.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_ActivatedCarriesTheRealStatus,
	"SimpleQuest.StepGate.ActivatedCarriesTheRealPrerequisiteStatus", QuestStepGateTest::Flags)
bool FQuestStepGate_ActivatedCarriesTheRealStatus::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FFixture F;
	if (!F.Build(*this)) return false;
	FQuestStepGateTestAccess::Prerequisites(F.Gated).AddFactLeaf(TAG_StepGate_DoorOpen);
	F.Register();
	F.ListenToTheOffer();
	if (!F.StartLive(*this, F.Gated)) return false;

	if (!TestEqual(TEXT("ACTIVATED events for Gated"), F.Listener->ActivatedStatuses.Num(), 1)) return false;
	const FQuestPrereqStatus& Heard = F.Listener->ActivatedStatuses[0];
	TestFalse(TEXT("ACTIVATED said Gated's prerequisites were met while the door was closed"), Heard.bSatisfied);
	const bool bListsTheDoor = Heard.Leaves.ContainsByPredicate([](const FQuestPrereqLeafStatus& Leaf)
	{
		return Leaf.LeafTag == TAG_StepGate_DoorOpen && !Leaf.bSatisfied;
	});
	TestTrue(TEXT("ACTIVATED listed the closed door as unmet"), bListsTheDoor);

	const FQuestCatchUpFanout::FTagReconstruction Late =
		FQuestCatchUpFanout::ReconstructTag(TAG_StepGate_Gated, TAG_StepGate_Gated, F.WorldState, F.QuestState);
	TestFalse(TEXT("ACTIVATED replayed to a late subscriber said Gated's prerequisites were met"), Late.PrereqStatus.bSatisfied);
	return true;
}

/** A running Step tells its subscribers each time its prerequisites are met or stop being met, whichever setting they gate. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_LiveStepReportsPrerequisiteFlips,
	"SimpleQuest.StepGate.LiveStepReportsPrerequisiteFlips", QuestStepGateTest::Flags)
bool FQuestStepGate_LiveStepReportsPrerequisiteFlips::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	for (const EPrerequisiteGateMode Mode : { EPrerequisiteGateMode::GatesProgression, EPrerequisiteGateMode::GatesCompletion })
	{
		const FString Setting = StaticEnum<EPrerequisiteGateMode>()->GetNameStringByValue(static_cast<int64>(Mode));

		FFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::SetGateMode(F.Gated, Mode);
		FQuestStepGateTestAccess::Prerequisites(F.Gated).AddFactLeaf(TAG_StepGate_DoorOpen);
		F.Register();
		F.ListenToTheOffer();
		F.ListenToPrerequisites();
		if (!F.StartLive(*this, F.Gated)) return false;

		F.WorldState->AddFact(TAG_StepGate_DoorOpen);
		F.WorldState->RemoveFact(TAG_StepGate_DoorOpen);
		TestEqual(*FString::Printf(TEXT("%s: the events Gated's subscribers heard, in order"), *Setting), F.Listener->SequenceText(),
			FString(TEXT("Activated, Started, PrereqsMet, PrereqsUnmet")));
	}
	return true;
}

/** The event is about the whole answer. With two prerequisites that must both be met, the first one says nothing. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_OnePrerequisiteOfTwoIsNotAFlip,
	"SimpleQuest.StepGate.OnePrerequisiteOfTwoIsNotAFlip", QuestStepGateTest::Flags)
bool FQuestStepGate_OnePrerequisiteOfTwoIsNotAFlip::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FFixture F;
	if (!F.Build(*this)) return false;
	FPrerequisiteExpression& Prerequisites = FQuestStepGateTestAccess::Prerequisites(F.Gated);
	const int32 AndIndex = Prerequisites.AddCombinator(EPrerequisiteExpressionType::And);
	Prerequisites.AddCombinatorChild(AndIndex, Prerequisites.AddFactLeaf(TAG_StepGate_DoorOpen));
	Prerequisites.AddCombinatorChild(AndIndex, Prerequisites.AddPathLeaf(TAG_StepGate_Source.GetTagName(), TAG_StepGate_Done.GetTagName()));
	Prerequisites.RootIndex = AndIndex;
	F.Register();
	F.ListenToPrerequisites();
	if (!F.StartLive(*this, F.Gated) || !F.StartLive(*this, F.Source)) return false;

	F.WorldState->AddFact(TAG_StepGate_DoorOpen);
	TestEqual(TEXT("events Gated's subscribers heard with only the door open"), F.Listener->Sequence.Num(), 0);
	if (!F.CompleteObjective(*this, F.Source)) return false;
	TestEqual(TEXT("the events Gated's subscribers heard once both were met"), F.Listener->SequenceText(), FString(TEXT("PrereqsMet")));
	return true;
}

/**
 * While a Step waits for its Giver, the flip comes first and ENABLED or DISABLED follows, if it follows at all. A block changes
 * whether the Step can be given, not whether its prerequisites are met, so it never publishes a flip.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_OfferReportsFlipsBeforeEnabled,
	"SimpleQuest.StepGate.OfferReportsFlipsBeforeEnabledAndDisabled", QuestStepGateTest::Flags)
bool FQuestStepGate_OfferReportsFlipsBeforeEnabled::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FFixture F;
	if (!F.Build(*this)) return false;
	FQuestStepGateTestAccess::Prerequisites(F.Gated).AddFactLeaf(TAG_StepGate_DoorOpen);
	F.Register();
	F.ListenToTheOffer();
	F.ListenToPrerequisites();
	F.Offer(TAG_StepGate_Gated);
	if (!TestTrue(TEXT("Gated waits for its Giver"), F.IsPendingGiver(TAG_StepGate_Gated))) return false;

	F.WorldState->AddFact(TAG_StepGate_DoorOpen);
	F.Block(TAG_StepGate_Gated);
	F.WorldState->RemoveFact(TAG_StepGate_DoorOpen);   // already not Enabled, so only the flip is news
	F.ClearBlock(TAG_StepGate_Gated);                  // and still not Enabled, with the door closed
	F.WorldState->AddFact(TAG_StepGate_DoorOpen);
	F.WorldState->RemoveFact(TAG_StepGate_DoorOpen);
	TestEqual(TEXT("the events Gated's subscribers heard, in order"), F.Listener->SequenceText(),
		FString(TEXT("Activated, PrereqsMet, Enabled, Blocked, Disabled, PrereqsUnmet, Unblocked, PrereqsMet, Enabled, PrereqsUnmet, Disabled")));
	return true;
}

/** A given Step keeps reporting after the give. ENABLED and DISABLED don't come back with it: there is nothing left to give. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_GivenStepKeepsReportingFlips,
	"SimpleQuest.StepGate.GivenStepKeepsReportingFlips", QuestStepGateTest::Flags)
bool FQuestStepGate_GivenStepKeepsReportingFlips::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FFixture F;
	if (!F.Build(*this)) return false;
	FQuestStepGateTestAccess::Prerequisites(F.Gated).AddFactLeaf(TAG_StepGate_DoorOpen);
	F.Register();
	F.ListenToTheOffer();
	F.ListenToPrerequisites();
	F.WorldState->AddFact(TAG_StepGate_DoorOpen);   // met, so the give is accepted
	if (!F.StartGiven(*this, F.Gated)) return false;

	F.WorldState->RemoveFact(TAG_StepGate_DoorOpen);
	F.WorldState->AddFact(TAG_StepGate_DoorOpen);
	TestEqual(TEXT("the events Gated's subscribers heard, in order"), F.Listener->SequenceText(),
		FString(TEXT("Activated, Enabled, Started, PrereqsUnmet, PrereqsMet")));
	return true;
}

/** When a flip releases a completion the Step was holding, subscribers hear the reason before the result. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_FlipComesBeforeTheCompletionItReleases,
	"SimpleQuest.StepGate.FlipComesBeforeTheCompletionItReleases", QuestStepGateTest::Flags)
bool FQuestStepGate_FlipComesBeforeTheCompletionItReleases::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FFixture F;
	if (!F.Build(*this)) return false;
	FQuestStepGateTestAccess::Prerequisites(F.Gated).AddFactLeaf(TAG_StepGate_DoorOpen);
	F.Register();
	F.ListenToPrerequisites();
	if (!F.StartLive(*this, F.Gated) || !F.CompleteObjective(*this, F.Gated)) return false;
	if (!TestTrue(TEXT("the manager holds Gated's completion"), F.IsHolding(TAG_StepGate_Gated))) return false;

	F.WorldState->AddFact(TAG_StepGate_DoorOpen);
	TestEqual(TEXT("the events Gated's subscribers heard, in order"), F.Listener->SequenceText(), FString(TEXT("PrereqsMet, Ended")));
	return true;
}

/** Once a Step ends, by completing or by being deactivated, its prerequisites are nobody's news and nothing is kept about them. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_EndedStepStopsReportingFlips,
	"SimpleQuest.StepGate.EndedStepStopsReportingFlips", QuestStepGateTest::Flags)
bool FQuestStepGate_EndedStepStopsReportingFlips::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	// Both ways of ending start the same: a running Step whose door has just opened, which is the one flip it should report.
	const auto StartAndOpenTheDoor = [this](FFixture& F) -> bool
	{
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::Prerequisites(F.Gated).AddFactLeaf(TAG_StepGate_DoorOpen);
		F.Register();
		F.ListenToPrerequisites();
		if (!F.StartLive(*this, F.Gated)) return false;
		F.WorldState->AddFact(TAG_StepGate_DoorOpen);
		return true;
	};
	const auto CloseAndOpenTheDoor = [](FFixture& F)
	{
		F.WorldState->RemoveFact(TAG_StepGate_DoorOpen);
		F.WorldState->AddFact(TAG_StepGate_DoorOpen);
	};

	{
		FFixture F;
		if (!StartAndOpenTheDoor(F) || !F.CompleteObjective(*this, F.Gated)) return false;
		if (!TestTrue(TEXT("completed: Gated completed"), F.IsCompleted(TAG_StepGate_Gated))) return false;
		TestFalse(TEXT("completed: quest state still keeps a prerequisite status for Gated"),
			F.QuestState->GetAllCachedPrereqStatus().Contains(TAG_StepGate_Gated));
		CloseAndOpenTheDoor(F);
		TestEqual(TEXT("completed: the events Gated's subscribers heard, in order"), F.Listener->SequenceText(), FString(TEXT("PrereqsMet, Ended")));
	}
	{
		FFixture F;
		if (!StartAndOpenTheDoor(F)) return false;
		F.Deactivate(TAG_StepGate_Gated);
		if (!TestFalse(TEXT("deactivated: Gated is Live"), F.IsLive(TAG_StepGate_Gated))) return false;
		TestFalse(TEXT("deactivated: quest state still keeps a prerequisite status for Gated"),
			F.QuestState->GetAllCachedPrereqStatus().Contains(TAG_StepGate_Gated));
		CloseAndOpenTheDoor(F);
		TestEqual(TEXT("deactivated: the events Gated's subscribers heard, in order"), F.Listener->SequenceText(), FString(TEXT("PrereqsMet")));
	}
	return true;
}

/**
 * A subscriber can meet the prerequisites from inside ACTIVATED, which has just told everyone they're unmet. The flip still
 * goes out, after ACTIVATED, or everyone who believed it would be left wrong.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_FlipInsideActivatedIsReported,
	"SimpleQuest.StepGate.FlipInsideActivatedIsReported", QuestStepGateTest::Flags)
bool FQuestStepGate_FlipInsideActivatedIsReported::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	{
		FFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::Prerequisites(F.Gated).AddFactLeaf(TAG_StepGate_DoorOpen);
		F.Register();
		F.ListenToTheOffer();
		F.ListenToPrerequisites();
		F.Listener->AnswerActivated = [&F]() { F.WorldState->AddFact(TAG_StepGate_DoorOpen); };
		if (!F.StartLive(*this, F.Gated)) return false;
		TestEqual(TEXT("with no Giver: the events Gated's subscribers heard, in order"), F.Listener->SequenceText(),
			FString(TEXT("Activated, PrereqsMet, Started")));
	}
	{
		FFixture F;
		if (!F.Build(*this)) return false;
		FQuestStepGateTestAccess::Prerequisites(F.Gated).AddFactLeaf(TAG_StepGate_DoorOpen);
		F.Register();
		F.ListenToTheOffer();
		F.ListenToPrerequisites();
		F.Listener->AnswerActivated = [&F]() { F.WorldState->AddFact(TAG_StepGate_DoorOpen); };
		F.Offer(TAG_StepGate_Gated);
		TestEqual(TEXT("with a Giver: the events Gated's subscribers heard, in order"), F.Listener->SequenceText(),
			FString(TEXT("Activated, PrereqsMet, Enabled")));
	}
	return true;
}

/**
 * A save keeps a running Step's facts, not where its prerequisites stood, so restoring its questline has to work that out again
 * and go on reporting. Set up as a load leaves things: the facts are already in world state when the questline is restored.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepGate_LiveStepReportsFlipsAfterALoad,
	"SimpleQuest.StepGate.LiveStepReportsFlipsAfterALoad", QuestStepGateTest::Flags)
bool FQuestStepGate_LiveStepReportsFlipsAfterALoad::RunTest(const FString& Parameters)
{
	using namespace QuestStepGateTest;

	FFixture F;
	if (!F.Build(*this)) return false;
	FQuestStepGateTestAccess::Prerequisites(F.Gated).AddFactLeaf(TAG_StepGate_DoorOpen);
	F.WorldState->AddFact(FQuestTagComposer::ResolveStateFactTag(TAG_StepGate_Gated, EQuestStateLeaf::Started));
	F.WorldState->AddFact(FQuestTagComposer::ResolveStateFactTag(TAG_StepGate_Gated, EQuestStateLeaf::Live));
	F.Restore();
	F.ListenToTheOffer();
	F.ListenToPrerequisites();
	if (!TestNotNull(TEXT("Gated's live test objective after the restore"), F.ObjectiveOf(F.Gated))) return false;
	TestFalse(TEXT("quest state says Gated's prerequisites are met after the restore"),
		F.QuestState->GetQuestPrereqStatus(TAG_StepGate_Gated).bSatisfied);

	F.WorldState->AddFact(TAG_StepGate_DoorOpen);
	F.WorldState->RemoveFact(TAG_StepGate_DoorOpen);
	TestEqual(TEXT("the events Gated's subscribers heard, in order"), F.Listener->SequenceText(), FString(TEXT("PrereqsMet, PrereqsUnmet")));
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS


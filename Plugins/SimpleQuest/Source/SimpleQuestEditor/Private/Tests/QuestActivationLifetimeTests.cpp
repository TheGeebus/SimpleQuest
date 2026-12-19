// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#if WITH_DEV_AUTOMATION_TESTS

#include "Resolver/Verification/QuestCompiledModelDump.h"
#include "Objectives/Examples/InteractAllTargetsObjective.h"
#include "Misc/EngineVersionComparison.h"
#include "UObject/UObjectHash.h"
#include "Debug/QuestPIEDebugChannel.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "Utilities/QuestPublicationFiles.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "BlueprintFunctionLibs/SimpleQuestBlueprintLibrary.h"
#include "Tests/QuestPlacementFixture.h"
#include "QuestRuntimeFixture.h"
#include "Components/QuestGiverComponent.h"
#include "Components/QuestObserverComponent.h"
#include "Components/QuestTriggerComponent.h"
#include "BlueprintAsync/QuestLifecycleObserver.h"
#include "Quests/QuestPrereqRuleNode.h"
#include "Subsystems/QuestManagerSubsystem.h"
#include "Events/QuestClearBlockRequestEvent.h"
#include "Components/QuestRewardRecipientComponent.h"
#include "EdGraph/EdGraph.h"
#include "EdGraphNode_Comment.h"
#include "Events/QuestActivationGroupTriggeredEvent.h"
#include "Events/QuestGivenEvent.h"
#include "Events/QuestUnblockedEvent.h"
#include "Editor.h"
#include "Engine/Engine.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "Framework/Commands/InputBindingManager.h"
#include "Framework/Commands/UICommandList.h"
#include "GameFramework/SaveGame.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformFileManager.h"
#include "GameplayTagsSettings.h"
#include "Kismet/GameplayStatics.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Misc/ScopedCVar.h"
#include "Nodes/Groups/QuestlineNode_ActivationGroupEntry.h"
#include "Nodes/Groups/QuestlineNode_ActivationGroupExit.h"
#include "Nodes/QuestlineNode_Entry.h"
#include "Nodes/QuestlineNode_Exit.h"
#include "Nodes/QuestlineNode_LinkedQuestline.h"
#include "Nodes/QuestlineNode_Quest.h"
#include "Nodes/Utility/QuestlineNode_AddFact.h"
#include "Nodes/Utility/QuestlineNode_PrereqGate.h"
#include "Nodes/Utility/QuestlineNode_Reward.h"
#include "Nodes/Utility/QuestlineNode_SetBlocked.h"
#include "Nodes/Prerequisites/QuestlineNode_PrerequisiteFactTag.h"
#include "Nodes/Prerequisites/QuestlineNode_PrerequisiteNot.h"
#include "PackageTools.h"
#include "Quests/QuestNodeBase.h"
#include "Quests/QuestStep.h"
#include "Quests/Quest.h"
#include "Quests/QuestRewardNode.h"
#include "Quests/Types/QuestAdvancementHold.h"
#include "Quests/Types/QuestResolutionRecord.h"
#include "Rewards/XPReward.h"
#include "Rewards/Modifiers/ClampAmountModifier.h"
#include "Rewards/Modifiers/RequireFactModifier.h"
#include "Rewards/Modifiers/ScaleAmountModifier.h"
#include "Rewards/RewardSetDataAsset.h"
#include "Resolver/JsonQuestDataFormat.h"
#include "Resolver/QuestDataBundle.h"
#include "Resolver/QuestInPlacePlan.h"
#include "Resolver/TsvQuestDataFormat.h"
#include "ScopedTransaction.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "Serialization/ObjectAndNameAsStringProxyArchive.h"
#include "SimpleQuestEditor.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Subsystems/QuestStateSubsystem.h"
#include "Subsystems/SignalSubsystem.h"
#include "Events/QuestTriggerDeactivatedEvent.h"
#include "Components/SimpleCoreObserverComponent.h"
#include "Resolver/QuestImportOperations.h"
#include "Events/QuestTriggerFiredEvent.h"
#include "Events/QuestTriggerResponseEvent.h"
#include "Events/QuestProgressRefusedEvent.h"
#include "Subsystems/WorldStateSubsystem.h"
#include "Tests/QuestCompileRewardObserver.h"
#include "Tests/QuestOperationTestObjects.h"
#include "Tests/QuestManagerExtensionProbe.h"
#include "Settings/SimpleQuestSettings.h"
#include "Tests/QuestExtensionListener.h"
#include "Tests/QuestGraphFixture.h"
#include "TimerManager.h"
#include "Toolkit/QuestlineGraphEditor.h"
#include "UObject/Linker.h"
#include "UObject/LinkerInstancingContext.h"
#include "UObject/SavePackage.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/StructOnScope.h"
#include "UObject/UnrealType.h"
#include "Utilities/QuestlineGraphCompiler.h"
#include "Utilities/QuestTagComposer.h"
#include "Utilities/ScopedFixtureGameplayTags.h"
#include "Utilities/SimpleQuestEditorUtils.h"

#include "Tests/QuestPublicationTestSupport.h"
#include "Tests/QuestObserverTestSupport.h"
namespace QuestBoundaryProbes
{
	template<typename T> constexpr bool CanActivate = requires(T& Value) { Value.Activate(FGameplayTag{}); };
	template<typename T> constexpr bool CanInjectOutcome = requires(T& Value) { Value.OnQuestObjectiveComplete.Broadcast(FGameplayTag{}, NAME_None); };
	template<typename T> constexpr bool CanInterrupt = requires(T& Value) { Value.MarkReleased(); };
	template<typename T> constexpr bool CanRewriteActivation = requires(T& Value) { Value.ReceivedRuntimeContext = FQuestObjectiveRuntimeContext{}; };
	template<typename T> constexpr bool CanReplace = requires(T& Value) { Value.ReplaceRegistry(FSimpleQuestSaveSnapshot{}); };
	template<typename T> constexpr bool CanReplaceHolds = requires(T& Value) { Value.ActiveHolds.Reset(); };
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestHeldFacts, "SimpleQuest.Hold.FactsForPlacedAndAliasTags",
	QuestCompilePublicationTests::Flags)
bool FQuestHeldFacts::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	QuestTestFixtures::FCompileFixture Child(*(TEXT("/Temp/") + UniqueName()));
	QuestTestFixtures::FCompileFixture Parent(*(TEXT("/Temp/") + UniqueName()));
	Child.Graph->SetQuestlineID(UniqueName());
	Parent.Graph->SetQuestlineID(UniqueName());
	if (!StartFirst(*Child.Graph)) return false;
	auto& Root = *Parent.Graph->QuestlineEdGraph;
	auto* Placement = AddNode<UQuestlineNode_LinkedQuestline>(Root);
	Placement->NodeLabel = FText::FromString(TEXT("Placement"));
	Placement->LinkedGraph = Child.Graph;
	FQuestlineGraphCompiler Compiler;
	if (!Wire(EntryOf(Root), TEXT("Entered"), Placement, TEXT("Activate")) || !Compiler.Compile(Parent.Graph)) return false;
	const FGameplayTag Step = StepTag(*Parent.Graph, TEXT("Placement.First"));
	const FGameplayTag Alias = FGameplayTag::RequestGameplayTag(FName(FString::Printf(TEXT("SimpleQuest.Questline.%s.First"),
		*Child.Graph->GetEffectiveID())), false);
	const auto Held = FQuestTagComposer::ResolveStateFactTag(Step, EQuestStateLeaf::Held);
	const auto HeldAlias = FQuestTagComposer::ResolveStateFactTag(Alias, EQuestStateLeaf::Held);
	if (!TestTrue(TEXT("Compile registers the Held facts for a fresh placement and alias"),
		Held.IsValid() && HeldAlias.IsValid() && Held != HeldAlias)) return false;
	const FQuestWorld Game;
	auto* Facts = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Parent.Graph);
	const auto A = USimpleQuestBlueprintLibrary::HoldQuestAdvancement(Game.World, Step, TEXT("A"));
	const auto B = USimpleQuestBlueprintLibrary::HoldQuestAdvancement(Game.World, Step, TEXT("B"));
	TestTrue(TEXT("An active hold publishes both facts"), Facts->HasFact(Held) && Facts->HasFact(HeldAlias));
	USimpleQuestBlueprintLibrary::ReleaseQuestAdvancement(Game.World, A);
	TestTrue(TEXT("The second hold retains both facts"), Facts->HasFact(Held) && Facts->HasFact(HeldAlias));
	USimpleQuestBlueprintLibrary::ReleaseQuestAdvancement(Game.World, B);
	return TestFalse(TEXT("Releasing the last hold clears both facts"), Facts->HasFact(Held) || Facts->HasFact(HeldAlias));
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestLinkedRewardVersions, "SimpleQuest.Compile.LinkedRewardVersions",
	QuestCompilePublicationTests::Flags)
bool FQuestLinkedRewardVersions::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	QuestTestFixtures::FCompileFixture Child(*(TEXT("/Temp/") + UniqueName()));
	QuestTestFixtures::FCompileFixture First(*(TEXT("/Temp/") + UniqueName()));
	QuestTestFixtures::FCompileFixture Second(*(TEXT("/Temp/") + UniqueName()));
	Child.Graph->SetQuestlineID(UniqueName());
	First.Graph->SetQuestlineID(UniqueName());
	Second.Graph->SetQuestlineID(UniqueName());
	const FGameplayTag Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	auto* Exit = AddNode<UQuestlineNode_Exit>(*Child.Graph->QuestlineEdGraph);
	Exit->OutcomeTag = Solved;
	if (!TestTrue(TEXT("The child has a reachable Solved exit"), Wire(StartFirst(*Child.Graph), TEXT("Any Outcome"), Exit, TEXT("Outcome")))) return false;
	const FGuid Reward = AddXP(*Child.Graph, Solved, 5);
	FQuestlineGraphCompiler Compiler;
	for (UQuestlineGraph* Parent : {First.Graph, Second.Graph})
	{
		auto& Root = *Parent->QuestlineEdGraph;
		auto* Placement = AddNode<UQuestlineNode_LinkedQuestline>(Root);
		Placement->NodeLabel = FText::FromString(TEXT("Placement"));
		Placement->LinkedGraph = Child.Graph;
		Placement->RebuildOutcomePinsFromLinkedGraph();
		if (!TestTrue(TEXT("Publish the parent's embedded child with the current reward"),
			Wire(EntryOf(Root), TEXT("Entered"), Placement, TEXT("Activate")) && Compiler.Compile(Parent))) return false;
		auto* AuthoredReward = Child.Graph->QuestlineRewards.FindChecked(Solved).Rewards[0].Get();
		FindFProperty<FIntProperty>(UXPReward::StaticClass(), TEXT("Amount"))->SetPropertyValue_InContainer(AuthoredReward, 10);
	}

	for (bool bRegisterFirstLast : {false, true})
	{
		const FQuestWorld Game;
		TStrongObjectPtr<UQuestCompileRewardObserver> Observer(NewObject<UQuestCompileRewardObserver>());
		ObserveXP(Game, *Observer, Reward);
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, bRegisterFirstLast ? Second.Graph : First.Graph);
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, bRegisterFirstLast ? First.Graph : Second.Graph);
		auto AdvertisedXP = [&](const UQuestlineGraph& Parent)
		{
			const auto Previews = USimpleQuestBlueprintLibrary::GetAdvertisedRewards(Game.World, StepTag(Parent, TEXT("Placement")), nullptr);
			const FQuestRewardPreviewList* List = Previews.Find(Solved);
			const auto* XP = List && List->Previews.Num() == 1 ? List->Previews[0].PreviewData.GetPtr<FQuestRewardAmount>() : nullptr;
			return XP ? XP->Amount : INDEX_NONE;
		};
		TestEqual(TEXT("First parent advertises the earlier reward"), AdvertisedXP(*First.Graph), 5);
		TestEqual(TEXT("Second parent advertises the later reward"), AdvertisedXP(*Second.Graph), 10);
		TestTrue(TEXT("The earlier child completes"), Complete(Game, *First.Graph, TEXT("Placement.First"), Solved));
		TestTrue(TEXT("The later child completes"), Complete(Game, *Second.Graph, TEXT("Placement.First"), Solved));
		TestTrue(TEXT("Each completion grants exactly its own version, independent of registration order"),
			Observer->Grants == 2 && Observer->Amounts == TArray<int32>{5, 10});
	}
	return true;
}

class FQuestCompileCompletionHold : public FAutomationTestBase
{
public:
	using FAutomationTestBase::FAutomationTestBase;
	bool RunVariant(const FString& Scenario);
};

bool FQuestCompileCompletionHold::RunVariant(const FString& Scenario)
{
	using namespace QuestCompilePublicationTests;
	QuestTestFixtures::FCompileFixture Fixture(*(TEXT("/Temp/") + UniqueName()));
	Fixture.Graph->SetQuestlineID(UniqueName());
	auto* Root = Fixture.Graph->QuestlineEdGraph.Get();
	auto* First = StartFirst(*Fixture.Graph);
	TArray<UQuestlineNode_Step*> Steps;
	Root->GetNodesOfClass(Steps);
	if (!First || Steps.Num() != 2) return false;
	auto* Second = Steps[0] == First ? Steps[1] : Steps[0];
	Second->PrerequisiteGateMode = EPrerequisiteGateMode::GatesCompletion;
	const auto Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	First->ObjectiveClass = UQuestCompileSolvedObjective::StaticClass();
	Second->ObjectiveClass = UQuestCompileSolvedObjective::StaticClass();
	First->RefreshOutcomePins();
	Second->RefreshOutcomePins();
	auto* Exit = AddNode<UQuestlineNode_Exit>(*Root);
	Exit->OutcomeTag = Solved;
	if (!TestTrue(TEXT("Both Steps start, and the Second waits for the First's outcome when completing"),
		Wire(EntryOf(*Root), TEXT("Entered"), Second, TEXT("Activate")) &&
		Wire(First, Solved.GetTagName(), Second, TEXT("Prerequisites")) &&
		Wire(Second, Solved.GetTagName(), Exit, TEXT("Outcome")))) return false;
	FQuestlineGraphCompiler Compiler;
	if (!TestTrue(TEXT("Compile the completion gate"), Compiler.Compile(Fixture.Graph))) return false;
	const FQuestWorld Game;
	auto* State = Game.Instance->GetSubsystem<UQuestStateSubsystem>();
	const FGameplayTag RootTag = Fixture.Graph->GetIdentityTag();
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Fixture.Graph);
	const auto Hold = USimpleQuestBlueprintLibrary::HoldQuestAdvancement(Game.World, StepTag(*Fixture.Graph, TEXT("First")), TEXT("Cutscene"), true);
	if (!Hold.IsValid() || !State) return false;
	const bool bFirst = Scenario == TEXT("PrerequisiteFirst");
	if (!TestTrue(TEXT("Both objectives complete successfully under the hold"),
		Complete(Game, *Fixture.Graph, bFirst ? TEXT("First") : TEXT("Second"), Solved)
		&& Complete(Game, *Fixture.Graph, bFirst ? TEXT("Second") : TEXT("First"), Solved))) return false;
	const bool bWaited = TestEqual(TEXT("The questline is unresolved while the source's advancement is held"),
		State->GetResolutionCount(RootTag), 0);
	USimpleQuestBlueprintLibrary::ReleaseQuestAdvancement(Game.World, Hold);
	return TestEqual(TEXT("Release finishes the questline without another fact event"), State->GetResolutionCount(RootTag), 1) && bWaited;
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestCompileCompletionHold_CompletionFirst, FQuestCompileCompletionHold, "SimpleQuest.Compile.ReplaysHeldCompletion.CompletionFirst", QuestCompilePublicationTests::Flags)
bool FQuestCompileCompletionHold_CompletionFirst::RunTest(const FString&)
{
	return RunVariant(TEXT("CompletionFirst"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestCompileCompletionHold_PrerequisiteFirst, FQuestCompileCompletionHold, "SimpleQuest.Compile.ReplaysHeldCompletion.PrerequisiteFirst", QuestCompilePublicationTests::Flags)
bool FQuestCompileCompletionHold_PrerequisiteFirst::RunTest(const FString&)
{
	return RunVariant(TEXT("PrerequisiteFirst"));
}

class FQuestCompileRewardOnceThroughGate : public FAutomationTestBase
{
public:
	using FAutomationTestBase::FAutomationTestBase;
	bool RunVariant(const FString& Scenario);
};

bool FQuestCompileRewardOnceThroughGate::RunVariant(const FString& Scenario)
{
	using namespace QuestCompilePublicationTests;
	QuestTestFixtures::FCompileFixture Fixture(*(TEXT("/Temp/") + UniqueName()));
	Fixture.Graph->SetQuestlineID(UniqueName());
	auto* Root = Fixture.Graph->QuestlineEdGraph.Get();
	const auto Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	auto* Step = StartFirst(*Fixture.Graph);
	if (!Step) return false;
	Step->ObjectiveClass = UQuestCompileSolvedObjective::StaticClass();
	Step->RefreshOutcomePins();

	auto* TestFact = AddNode<UQuestlineNode_PrerequisiteFactTag>(*Root);
	TestFact->FactTag = Solved;
	auto* Gate = AddNode<UQuestlineNode_PrereqGate>(*Root);
	for (auto* From : {static_cast<UEdGraphNode*>(Step), static_cast<UEdGraphNode*>(Gate)})
	{
		auto* Exit = AddNode<UQuestlineNode_Exit>(*Root);
		Exit->OutcomeTag = Solved;
		if (!Wire(From, From == Step ? TEXT("Any Outcome") : TEXT("Forward"), Exit, TEXT("Outcome"))) return false;
	}
	if (!TestTrue(TEXT("The Gate receives the named output and checks a separate condition"),
		Wire(Step, Solved.GetTagName(), Gate, TEXT("Enter"))
		&& Wire(TestFact, TEXT("Exit"), Gate, TEXT("Prerequisites")))) return false;

	const FGuid Reward = AddXP(*Fixture.Graph, Solved, 5);
	FQuestlineGraphCompiler Compiler;
	if (!TestTrue(TEXT("Compile direct and conditional routes to a single completion"), Compiler.Compile(Fixture.Graph))) return false;

	const FQuestWorld Game;
	TStrongObjectPtr<UQuestCompileRewardObserver> Observer(NewObject<UQuestCompileRewardObserver>());
	ObserveXP(Game, *Observer, Reward);
	auto* Facts = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
	auto* State = Game.Instance->GetSubsystem<UQuestStateSubsystem>();
	if (!Facts || !State) return false;
	if (Scenario == TEXT("Immediate")) Facts->AddFact(Solved);
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Fixture.Graph);
	if (!Complete(Game, *Fixture.Graph, TEXT("First"), Solved)) return false;
	if (Scenario == TEXT("Deferred")) Facts->AddFact(Solved);
	const auto RootTag = Fixture.Graph->GetIdentityTag();
	const bool bRewardOnce = TestEqual(TEXT("Both routes award XP once"), Observer->Grants, 1);
	const bool bResolveOnce = TestEqual(TEXT("Both routes record one completion"), State->GetResolutionCount(RootTag), 1);

	USimpleQuestBlueprintLibrary::ActivateQuest(Game.World, StepTag(*Fixture.Graph, TEXT("First")));
	if (!Complete(Game, *Fixture.Graph, TEXT("First"), Solved)) return false;
	return TestEqual(TEXT("A second independent completion still earns its reward"), Observer->Grants, 2)
		&& TestEqual(TEXT("Independent completions are distinct even in one frame"), State->GetResolutionCount(RootTag), 2)
		&& bRewardOnce && bResolveOnce;
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestCompileRewardOnceThroughGate_Deferred, FQuestCompileRewardOnceThroughGate, "SimpleQuest.Compile.RewardsOnceThroughGate.Deferred", QuestCompilePublicationTests::Flags)
bool FQuestCompileRewardOnceThroughGate_Deferred::RunTest(const FString&)
{
	return RunVariant(TEXT("Deferred"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestCompileRewardOnceThroughGate_Immediate, FQuestCompileRewardOnceThroughGate, "SimpleQuest.Compile.RewardsOnceThroughGate.Immediate", QuestCompilePublicationTests::Flags)
bool FQuestCompileRewardOnceThroughGate_Immediate::RunTest(const FString&)
{
	return RunVariant(TEXT("Immediate"));
}

class FQuestDelayedCompletionIdentity : public FAutomationTestBase
{
public:
	using FAutomationTestBase::FAutomationTestBase;
	bool RunVariant(const FString& Scenario);
};

bool FQuestDelayedCompletionIdentity::RunVariant(const FString& Scenario)
{
	using namespace QuestCompilePublicationTests;
	const bool bWrapper = Scenario.StartsWith(TEXT("Wrapper"));
	const bool bRestore = Scenario.EndsWith(TEXT("AfterRestore"));
	const bool bCaptureDuringGrant = Scenario == TEXT("CaptureInFirstGateReward");
	const bool bEndDuringGrant = Scenario == TEXT("EndInFirstGateReward");
	auto& SelectedManager = GetMutableDefault<USimpleQuestSettings>()->QuestManagerClass;
	const TGuardValue<TSoftClassPtr<UQuestManagerSubsystem>> Scope(SelectedManager,
		bRestore ? TSoftClassPtr<UQuestManagerSubsystem>(UQuestManagerExtensionProbe::StaticClass()) : SelectedManager);
	QuestTestFixtures::FCompileFixture Fixture(*(TEXT("/Temp/") + UniqueName()));
	Fixture.Graph->SetQuestlineID(UniqueName());
	auto& Root = *Fixture.Graph->QuestlineEdGraph;
	const FGameplayTag Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	const TCHAR* StepPath = bWrapper ? TEXT("Wrapper.First") : TEXT("First");
	UQuestlineNode_Quest* Wrapper = nullptr;
	UEdGraph* Level = &Root;
	UQuestlineNode_Step* Step = nullptr;
	if (bWrapper)
	{
		Wrapper = AddNode<UQuestlineNode_Quest>(Root);
		Wrapper->NodeLabel = FText::FromString(TEXT("Wrapper"));
		Level = Wrapper->GetInnerGraph();
		Step = AddNode<UQuestlineNode_Step>(*Level);
		Step->NodeLabel = FText::FromString(TEXT("First"));
		if (!Wire(EntryOf(Root), TEXT("Entered"), Wrapper, TEXT("Activate"))
			|| !Wire(EntryOf(*Level), TEXT("Entered"), Step, TEXT("Activate"))) return false;
	}
	else Step = StartFirst(*Fixture.Graph);
	if (!Step) return false;
	Step->ObjectiveClass = UQuestCompileSolvedObjective::StaticClass();
	Step->RefreshOutcomePins();
	const auto AddExit = [&]()
	{
		auto* Exit = AddNode<UQuestlineNode_Exit>(*Level);
		Exit->OutcomeTag = Solved;
		return Exit;
	};
	auto* Fact = AddNode<UQuestlineNode_PrerequisiteFactTag>(*Level);
	Fact->FactTag = Solved;
	auto* Gate = AddNode<UQuestlineNode_PrereqGate>(*Level);
	if (!TestTrue(TEXT("Each completion reaches the gate while the shared fact is absent"),
		Wire(Step, Solved.GetTagName(), Gate, TEXT("Enter")) && Wire(Fact, TEXT("Exit"), Gate, TEXT("Prerequisites"))
		&& Wire(Gate, TEXT("Forward"), AddExit(), TEXT("Outcome")))) return false;

	FGuid Reward;
	if (Wrapper)
	{
		if (!Wire(Step, TEXT("Any Outcome"), AddExit(), TEXT("Outcome"))) return false;
		Wrapper->RebuildOutcomePinsFromInnerGraph();
		auto* Grant = AddNode<UQuestlineNode_Reward>(Root);
		auto* XP = NewObject<UXPReward>(Grant);
		Reward = XP->RewardGuid = FGuid::NewGuid();
		FindFProperty<FIntProperty>(UXPReward::StaticClass(), TEXT("Amount"))->SetPropertyValue_InContainer(XP, 5);
		Grant->Rewards.Add(XP);
		if (!Wire(Wrapper, Solved.GetTagName(), Grant, TEXT("Enter"))) return false;
	}
	else Reward = AddXP(*Fixture.Graph, Solved, 5);
	FQuestlineGraphCompiler Compiler;
	if (!TestTrue(TEXT("Compile the conditional route"), Compiler.Compile(Fixture.Graph))) return false;

	FSimpleQuestSaveSnapshot Snapshot;
	const FGameplayTag Completion = bWrapper ? StepTag(*Fixture.Graph, TEXT("Wrapper")) : Fixture.Graph->GetIdentityTag();
	const auto CheckAfterFact = [&](const FQuestWorld& Game, const UQuestCompileRewardObserver& Observer, int32 ExpectedGrants)
	{
		Game.Instance->GetSubsystem<UWorldStateSubsystem>()->AddFact(Solved);
		return TestEqual(TEXT("The fact grants once per still-unpublished completion"), Observer.Grants, ExpectedGrants)
			&& TestEqual(TEXT("Two originating events produce two resolution records"),
				Game.Instance->GetSubsystem<UQuestStateSubsystem>()->GetResolutionCount(Completion), 2);
	};
	{
		const FQuestWorld Game;
		TStrongObjectPtr<UQuestCompileRewardObserver> Observer(NewObject<UQuestCompileRewardObserver>());
		ObserveXP(Game, *Observer, Reward);
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Fixture.Graph);
		if (!Complete(Game, *Fixture.Graph, StepPath, Solved)) return false;
		USimpleQuestBlueprintLibrary::ActivateQuest(Game.World, StepTag(*Fixture.Graph, StepPath));
		if (!Complete(Game, *Fixture.Graph, StepPath, Solved)) return false;
		if (!TestEqual(TEXT("Only the direct wrapper route grants before the fact"), Observer->Grants, bWrapper ? 2 : 0)) return false;
		if (bEndDuringGrant)
		{
			Observer->FirstGrant = [&] { USimpleQuestBlueprintLibrary::EndQuestlineRun(Game.World, Fixture.Graph); };
			Game.Instance->GetSubsystem<UWorldStateSubsystem>()->AddFact(Solved);
			return TestEqual(TEXT("Stopping in the first reward cancels the remaining Gate arrival"), Observer->Grants, 1)
				&& TestEqual(TEXT("The first completed resolution stays in history"),
					Game.Instance->GetSubsystem<UQuestStateSubsystem>()->GetResolutionCount(Completion), 1);
		}
		if (bCaptureDuringGrant)
		{
			Observer->FirstGrant = [&]
			{
				FSimpleQuestSaveSnapshot Partial;
				TestEqual(TEXT("Capture cannot take a partial Gate dispatch"),
					USimpleQuestBlueprintLibrary::TryCaptureQuestState(Game.World, Partial), EQuestSnapshotCaptureResult::Busy);
				Game.Instance->GetTimerManager().SetTimerForNextTick([&]
				{
					TestEqual(TEXT("Capture after dispatch succeeds"), USimpleQuestBlueprintLibrary::TryCaptureQuestState(Game.World,
						Snapshot), EQuestSnapshotCaptureResult::Captured);
				});
			};
			if (!CheckAfterFact(Game, *Observer, 2)) return false;
			Game.Instance->GetTimerManager().Tick(0.016f);
		}
		else
		{
			if (!bRestore) return CheckAfterFact(Game, *Observer, 2);
			Snapshot = USimpleQuestBlueprintLibrary::CaptureQuestState(Game.World);
			if (!TestTrue(TEXT("The save captures both waiting events"), Snapshot.DeferredEntryQueues.Num() == 1
				&& Snapshot.DeferredEntryQueues.CreateConstIterator().Value().Activations.Num() == 2)) return false;
			// Author the old map independently of the base hook. Both arrivals must
			// still be captured and replayed with the canonical owner.
			if (!TestEqual(TEXT("One waiting placement"), Snapshot.DeferredActivations.Num(), 1)) return false;
			const auto Waiting = Snapshot.DeferredActivations.CreateConstIterator();
			const auto Key = Waiting.Key();
			const auto Placement = Snapshot.RequiredPlacements.FindChecked(Key).Placement;
			if (!TestTrue(TEXT("Legacy wait uses another key"), Placement != Key)) return false;
			auto* Manager = CastChecked<UQuestManagerExtensionProbe>(Game.Instance->GetSubsystem<UQuestManagerSubsystem>());
			Manager->DeferredOverride = [Placement, Context = Waiting.Value()]
			{
				return TMap<FGuid, FQuestObjectiveRuntimeContext>{{Placement, Context}};
			};
			FSimpleQuestSaveSnapshot Legacy;
			const auto Captured = USimpleQuestBlueprintLibrary::TryCaptureWithoutAdvancing(Game.World, Legacy);
			Manager->DeferredOverride = nullptr;
			if (!TestTrue(TEXT("Custom deferred capture keeps both arrivals"),
				Captured == EQuestSnapshotCaptureResult::Captured && Legacy.DeferredActivations.Contains(Key)
				&& Legacy.DeferredEntryQueues.Num() == 1 && Legacy.DeferredEntryQueues.Contains(Key)
				&& Legacy.DeferredEntryQueues.FindChecked(Key).Activations.Num() == 2)) return false;
			Snapshot = MoveTemp(Legacy);
		}
	}
	const FQuestWorld Restored;
	TStrongObjectPtr<UQuestCompileRewardObserver> Observer(NewObject<UQuestCompileRewardObserver>());
	ObserveXP(Restored, *Observer, Reward);
	USimpleQuestBlueprintLibrary::RestoreQuestState(Restored.World, Snapshot);
	return CheckAfterFact(Restored, *Observer, bWrapper || bCaptureDuringGrant ? 0 : 2);
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestDelayedCompletionIdentity_CaptureInFirstGateReward, FQuestDelayedCompletionIdentity, "SimpleQuest.Compile.DelayedCompletionIdentity.CaptureInFirstGateReward", QuestCompilePublicationTests::Flags)
bool FQuestDelayedCompletionIdentity_CaptureInFirstGateReward::RunTest(const FString&)
{
	return RunVariant(TEXT("CaptureInFirstGateReward"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestDelayedCompletionIdentity_EndInFirstGateReward, FQuestDelayedCompletionIdentity, "SimpleQuest.Compile.DelayedCompletionIdentity.EndInFirstGateReward", QuestCompilePublicationTests::Flags)
bool FQuestDelayedCompletionIdentity_EndInFirstGateReward::RunTest(const FString&)
{
	return RunVariant(TEXT("EndInFirstGateReward"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestDelayedCompletionIdentity_Gate, FQuestDelayedCompletionIdentity, "SimpleQuest.Compile.DelayedCompletionIdentity.Gate", QuestCompilePublicationTests::Flags)
bool FQuestDelayedCompletionIdentity_Gate::RunTest(const FString&)
{
	return RunVariant(TEXT("Gate"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestDelayedCompletionIdentity_GateAfterRestore, FQuestDelayedCompletionIdentity, "SimpleQuest.Compile.DelayedCompletionIdentity.GateAfterRestore", QuestCompilePublicationTests::Flags)
bool FQuestDelayedCompletionIdentity_GateAfterRestore::RunTest(const FString&)
{
	return RunVariant(TEXT("GateAfterRestore"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestDelayedCompletionIdentity_Wrapper, FQuestDelayedCompletionIdentity, "SimpleQuest.Compile.DelayedCompletionIdentity.Wrapper", QuestCompilePublicationTests::Flags)
bool FQuestDelayedCompletionIdentity_Wrapper::RunTest(const FString&)
{
	return RunVariant(TEXT("Wrapper"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestDelayedCompletionIdentity_WrapperAfterRestore, FQuestDelayedCompletionIdentity, "SimpleQuest.Compile.DelayedCompletionIdentity.WrapperAfterRestore", QuestCompilePublicationTests::Flags)
bool FQuestDelayedCompletionIdentity_WrapperAfterRestore::RunTest(const FString&)
{
	return RunVariant(TEXT("WrapperAfterRestore"));
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestEndAfterRecompile, "SimpleQuest.Compile.EndRunAfterRecompile",
	QuestCompilePublicationTests::Flags)
bool FQuestEndAfterRecompile::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	QuestTestFixtures::FCompileFixture A(*(TEXT("/Temp/") + UniqueName()));
	QuestTestFixtures::FCompileFixture B(*(TEXT("/Temp/") + UniqueName()));
	A.Graph->SetQuestlineID(UniqueName());
	B.Graph->SetQuestlineID(UniqueName());
	SetReplay(*A.Graph, true);
	AssignMissingPlacementIds(*A.Graph);
	AssignMissingPlacementIds(*B.Graph);
	FQuestlineGraphCompiler Compiler;
	if (!TestTrue(TEXT("Two independent quests have playable entries"), StartFirst(*A.Graph) && StartFirst(*B.Graph)
		&& Compiler.Compile(A.Graph) && Compiler.Compile(B.Graph))) return false;
	const FQuestWorld Game;
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, A.Graph);
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, B.Graph);
	if (!TestTrue(TEXT("Both objectives are active"), Game.IsActive(*A.Graph, TEXT("First")) && Game.IsActive(*B.Graph, TEXT("First")))) return false;
	FSimpleQuestSaveSnapshot Snapshot;
	if (!TestEqual(TEXT("Both active placements can be saved"), USimpleQuestBlueprintLibrary::TryCaptureQuestState(Game.World, Snapshot),
		EQuestSnapshotCaptureResult::Captured)) return false;
	TArray<UQuestlineNode_Step*> Steps;
	A.Graph->QuestlineEdGraph->GetNodesOfClass(Steps);
	EntryOf(*A.Graph->QuestlineEdGraph)->FindPinChecked(TEXT("Entered"))->BreakAllPinLinks();
	if (!TestTrue(TEXT("Recompile the asset with a different entry"),
		Steps.Num() == 2 && Wire(EntryOf(*A.Graph->QuestlineEdGraph), TEXT("Entered"), Steps[1], TEXT("Activate"))
		&& Compiler.Compile(A.Graph))) return false;
	USimpleQuestBlueprintLibrary::EndQuestlineRun(Game.World, A.Graph);
	TestFalse(TEXT("End releases the objective held by the current game instance"), Game.IsActive(*A.Graph, TEXT("First")));
	TestTrue(TEXT("The other quest is still playing"), Game.IsActive(*B.Graph, TEXT("First")));
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, A.Graph);
	TestTrue(TEXT("Replay in the same game instance uses its published entry"), Game.IsActive(*A.Graph, TEXT("First")));
	TestFalse(TEXT("Replay does not start the entry of the recompiled asset"), Game.IsActive(*A.Graph, TEXT("Second")));
	USimpleQuestBlueprintLibrary::EndQuestlineRun(Game.World, A.Graph);
	if (!TestFalse(TEXT("Restore must reactivate the original objective"), Game.IsActive(*A.Graph, TEXT("First")))) return false;
	if (!RestoreChecked(*this, Game.World, Snapshot)) return false;
	return TestTrue(TEXT("Restore uses the registered instance after recompile"), Game.IsActive(*A.Graph, TEXT("First")));
}

class FQuestDirectRewardStopsForward : public FAutomationTestBase
{
public:
	using FAutomationTestBase::FAutomationTestBase;
	bool RunVariant(const FString& Scenario);
};

bool FQuestDirectRewardStopsForward::RunVariant(const FString& Scenario)
{
	using namespace QuestCompilePublicationTests;
	QuestTestFixtures::FCompileFixture Fixture(*(TEXT("/Temp/") + UniqueName()));
	Fixture.Graph->SetQuestlineID(UniqueName());
	UEdGraph& Graph = *Fixture.Graph->QuestlineEdGraph;
	TArray<UQuestlineNode_Step*> Steps;
	Graph.GetNodesOfClass(Steps);
	auto* First = StartFirst(*Fixture.Graph);
	const auto Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	const bool bOnRecord = Scenario.EndsWith(TEXT("OnRootRecord"));
	const bool bOnRootEnded = bOnRecord || Scenario.EndsWith(TEXT("OnRootEnded"));
	const bool bReset = Scenario.StartsWith(TEXT("Reset"));
	const bool bTwoRewards = Scenario.EndsWith(TEXT("SecondGrant")) || Scenario == TEXT("ResetBetweenGrants");
	const bool bBlockSecond = bTwoRewards && Scenario != TEXT("AllowedSecondGrant");
	const FString FactName = TEXT("SimpleQuest.Automation.") + UniqueName();
	FGameplayTag BlockingFact;
	const FScopedFixtureGameplayTags FactTags(TEXT("SimpleQuest"), TEXT("SimpleQuest"), {{BlockingFact, *FactName}});
	FGuid RewardID;
	FGuid SecondID;
	if (bOnRootEnded)
	{
		auto* Exit = AddNode<UQuestlineNode_Exit>(Graph);
		Exit->OutcomeTag = Solved;
		if (!Wire(First, TEXT("Any Outcome"), Exit, TEXT("Outcome"))) return false;
		RewardID = AddXP(*Fixture.Graph, Solved, 25);
	}
	else
	{
		auto* Grant = AddNode<UQuestlineNode_Reward>(Graph);
		if (!Wire(First, TEXT("Any Outcome"), Grant, TEXT("Enter")) || !Wire(Grant, TEXT("Forward"), Steps[1], TEXT("Activate"))) return false;
		auto* Reward = NewObject<UXPReward>(Grant);
		Reward->RewardGuid = FGuid::NewGuid();
		RewardID = Reward->RewardGuid;
		FindFProperty<FIntProperty>(UXPReward::StaticClass(), TEXT("Amount"))->SetPropertyValue_InContainer(Reward, 25);
		Grant->Rewards.Add(Reward);
		if (bTwoRewards)
		{
			auto* SecondReward = NewObject<UXPReward>(Grant);
			SecondID = SecondReward->RewardGuid = FGuid::NewGuid();
			FindFProperty<FIntProperty>(UXPReward::StaticClass(), TEXT("Amount"))->SetPropertyValue_InContainer(SecondReward, 100);
			auto* Condition = NewObject<URequireFactModifier>(SecondReward);
			const auto* FactField = FindFProperty<FStructProperty>(Condition->GetClass(), TEXT("RequiredFact"));
			*FactField->ContainerPtrToValuePtr<FGameplayTag>(Condition) = BlockingFact;
			FindFProperty<FBoolProperty>(Condition->GetClass(), TEXT("bRequireAbsent"))->SetPropertyValue_InContainer(Condition, true);
			AppendModifier(*SecondReward, *Condition);
			Grant->Rewards.Add(SecondReward);
		}
	}
	FQuestlineGraphCompiler Compiler;
	if (!Compiler.Compile(Fixture.Graph)) return false;
	const FQuestWorld Game;
	if (!Game.World) return false;
	AActor* Actor = Game.World->SpawnActor<AActor>();
	if (!Actor) return false;
	auto* Receiver = NewObject<UQuestRewardRecipientComponent>(Actor);
	Receiver->ReactsToRewardTypes.Add(FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Reward.Experience")));
	TStrongObjectPtr<UQuestCompileRewardObserver> Observer(NewObject<UQuestCompileRewardObserver>());
	TStrongObjectPtr<UQuestCompileRewardObserver> SecondGrant(NewObject<UQuestCompileRewardObserver>());
	if (bTwoRewards) ObserveXP(Game, *SecondGrant, SecondID);
	if (bBlockSecond) Game.Instance->GetSubsystem<UWorldStateSubsystem>()->AddFact(BlockingFact);
	Observer->ExpectedReward = RewardID;
	Receiver->OnRewardGranted.AddDynamic(Observer.Get(), &UQuestCompileRewardObserver::OnRecipientGrant);
	Actor->AddInstanceComponent(Receiver);
	Receiver->RegisterComponent();
	if (!Actor->HasActorBegunPlay()) Actor->DispatchBeginPlay();
	const auto Stop = [&]
	{
		if (bReset) USimpleQuestBlueprintLibrary::ResetQuestState(Game.World);
		else USimpleQuestBlueprintLibrary::EndQuestlineRun(Game.World, Fixture.Graph);
	};
	const FGameplayTag Root = Fixture.Graph->GetIdentityTag();
	TStrongObjectPtr<UQuestEditingStartObserver> RootEnded(NewObject<UQuestEditingStartObserver>());
	if (bOnRootEnded)
	{
		RootEnded->FirstStart = Stop;
		auto* Signals = Game.Instance->GetSubsystem<USignalSubsystem>();
		if (bOnRecord)
			Signals->SubscribeMessage(Root, RootEnded.Get(), &UQuestEditingStartObserver::ObserveResolution, FSignalRoutingDefaults::ExactOnly);
		else
			Signals->SubscribeMessage(Root, RootEnded.Get(), &UQuestEditingStartObserver::ObserveEnded, FSignalRoutingDefaults::ExactOnly);
	}
	else if (bReset || Scenario == TEXT("EndOnGrant")) Observer->FirstGrant = Stop;
	const FGameplayTag Second = StepTag(*Fixture.Graph, TEXT("Second"));
	TStrongObjectPtr<UQuestEditingStartObserver> Successor(NewObject<UQuestEditingStartObserver>());
	Game.Instance->GetSubsystem<USignalSubsystem>()->SubscribeMessage(Second, Successor.Get(),
		&UQuestEditingStartObserver::Observe, FSignalRoutingDefaults::ExactOnly);
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Fixture.Graph);
	if (!Complete(Game, *Fixture.Graph, TEXT("First"), Solved, bTwoRewards ? Actor : nullptr)) return false;
	const auto* State = Game.Instance->GetSubsystem<UQuestStateSubsystem>();
	if (bOnRootEnded)
	{
		const int32 Expected = bReset ? 0 : 1;
		return TestEqual(TEXT("A root reward belongs to the session accepting its completion"), Observer->Grants, Expected)
			&& TestEqual(TEXT("End keeps root history and Reset clears it"), State->GetResolutionCount(Root), Expected);
	}
	if (bTwoRewards && !TestEqual(TEXT("The second grant uses only the active session's world state"), SecondGrant->Grants, bBlockSecond ? 0 : 1)) return false;
	const bool bNormal = Scenario == TEXT("Normal") || (bTwoRewards && !bReset);
	return TestEqual(TEXT("The recipient receives the original grant exactly once"), Observer->Amounts, TArray<int32>{25})
		&& TestTrue(TEXT("Only a current run continues from Grant Rewards to the next Step"), Successor->Starts == (bNormal ? 1 : 0)
			&& State->GetEntryCount(Second) == (bNormal ? 1 : 0) && Game.IsActive(*Fixture.Graph, TEXT("Second")) == bNormal);
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestDirectRewardStopsForward_AllowedSecondGrant, FQuestDirectRewardStopsForward, "SimpleQuest.Runtime.DirectRewardStopsForward.AllowedSecondGrant", QuestCompilePublicationTests::Flags)
bool FQuestDirectRewardStopsForward_AllowedSecondGrant::RunTest(const FString&)
{
	return RunVariant(TEXT("AllowedSecondGrant"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestDirectRewardStopsForward_BlockedSecondGrant, FQuestDirectRewardStopsForward, "SimpleQuest.Runtime.DirectRewardStopsForward.BlockedSecondGrant", QuestCompilePublicationTests::Flags)
bool FQuestDirectRewardStopsForward_BlockedSecondGrant::RunTest(const FString&)
{
	return RunVariant(TEXT("BlockedSecondGrant"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestDirectRewardStopsForward_EndOnGrant, FQuestDirectRewardStopsForward, "SimpleQuest.Runtime.DirectRewardStopsForward.EndOnGrant", QuestCompilePublicationTests::Flags)
bool FQuestDirectRewardStopsForward_EndOnGrant::RunTest(const FString&)
{
	return RunVariant(TEXT("EndOnGrant"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestDirectRewardStopsForward_EndOnRootEnded, FQuestDirectRewardStopsForward, "SimpleQuest.Runtime.DirectRewardStopsForward.EndOnRootEnded", QuestCompilePublicationTests::Flags)
bool FQuestDirectRewardStopsForward_EndOnRootEnded::RunTest(const FString&)
{
	return RunVariant(TEXT("EndOnRootEnded"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestDirectRewardStopsForward_EndOnRootRecord, FQuestDirectRewardStopsForward, "SimpleQuest.Runtime.DirectRewardStopsForward.EndOnRootRecord", QuestCompilePublicationTests::Flags)
bool FQuestDirectRewardStopsForward_EndOnRootRecord::RunTest(const FString&)
{
	return RunVariant(TEXT("EndOnRootRecord"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestDirectRewardStopsForward_Normal, FQuestDirectRewardStopsForward, "SimpleQuest.Runtime.DirectRewardStopsForward.Normal", QuestCompilePublicationTests::Flags)
bool FQuestDirectRewardStopsForward_Normal::RunTest(const FString&)
{
	return RunVariant(TEXT("Normal"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestDirectRewardStopsForward_ResetBetweenGrants, FQuestDirectRewardStopsForward, "SimpleQuest.Runtime.DirectRewardStopsForward.ResetBetweenGrants", QuestCompilePublicationTests::Flags)
bool FQuestDirectRewardStopsForward_ResetBetweenGrants::RunTest(const FString&)
{
	return RunVariant(TEXT("ResetBetweenGrants"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestDirectRewardStopsForward_ResetOnGrant, FQuestDirectRewardStopsForward, "SimpleQuest.Runtime.DirectRewardStopsForward.ResetOnGrant", QuestCompilePublicationTests::Flags)
bool FQuestDirectRewardStopsForward_ResetOnGrant::RunTest(const FString&)
{
	return RunVariant(TEXT("ResetOnGrant"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestDirectRewardStopsForward_ResetOnRootEnded, FQuestDirectRewardStopsForward, "SimpleQuest.Runtime.DirectRewardStopsForward.ResetOnRootEnded", QuestCompilePublicationTests::Flags)
bool FQuestDirectRewardStopsForward_ResetOnRootEnded::RunTest(const FString&)
{
	return RunVariant(TEXT("ResetOnRootEnded"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestDirectRewardStopsForward_ResetOnRootRecord, FQuestDirectRewardStopsForward, "SimpleQuest.Runtime.DirectRewardStopsForward.ResetOnRootRecord", QuestCompilePublicationTests::Flags)
bool FQuestDirectRewardStopsForward_ResetOnRootRecord::RunTest(const FString&)
{
	return RunVariant(TEXT("ResetOnRootRecord"));
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestEndDuringLiveFact, "SimpleQuest.Runtime.EndDuringLiveFact",
	QuestCompilePublicationTests::Flags)
bool FQuestEndDuringLiveFact::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	QuestTestFixtures::FCompileFixture Child(*(TEXT("/Temp/") + UniqueName()));
	QuestTestFixtures::FCompileFixture Parent(*(TEXT("/Temp/") + UniqueName()));
	QuestTestFixtures::FCompileFixture Other(*(TEXT("/Temp/") + UniqueName()));
	Child.Graph->SetQuestlineID(UniqueName());
	Parent.Graph->SetQuestlineID(UniqueName());
	Other.Graph->SetQuestlineID(UniqueName());
	if (!StartFirst(*Child.Graph)) return false;
	FQuestlineGraphCompiler Compiler;
	if (!Compiler.Compile(Child.Graph)) return false;
	for (UQuestlineGraph* Graph : {Parent.Graph, Other.Graph})
	{
		auto& Root = *Graph->QuestlineEdGraph;
		auto* Placement = AddNode<UQuestlineNode_LinkedQuestline>(Root);
		Placement->NodeLabel = INVTEXT("Placement");
		Placement->LinkedGraph = Child.Graph;
		if (!Wire(EntryOf(Root), TEXT("Entered"), Placement, TEXT("Activate")) || !Compiler.Compile(Graph)) return false;
	}
	const auto Node = StepTag(*Parent.Graph, TEXT("Placement.First"));
	const auto Alias = StepTag(*Child.Graph, TEXT("First"));
	const auto Live = FQuestTagComposer::ResolveStateFactTag(Node, EQuestStateLeaf::Live);
	const auto AliasLive = FQuestTagComposer::ResolveStateFactTag(Alias, EQuestStateLeaf::Live);
	if (!TestTrue(TEXT("The placement and its source have distinct registered fact channels"), Live.IsValid() && AliasLive.IsValid() && Live != AliasLive)) return false;
	for (int32 Scenario = 0; Scenario != 5; ++Scenario)
	{
		const FQuestWorld Game;
		if (!Game.World) return false;
		const auto* Facts = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
		const bool bStopOnFact = Scenario >= 1 && Scenario <= 3;
		const bool bOtherLive = Scenario >= 3;
		if (bOtherLive)
		{
			USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Other.Graph);
			if (!TestTrue(TEXT("The other parent contributes once before the new launch"), Game.IsActive(*Other.Graph, TEXT("Placement.First"))
				&& Facts->GetFactValue(AliasLive) == 1)) return false;
		}
		bool bSawFact = false;
		TStrongObjectPtr<UQuestEditingStartObserver> Observer(NewObject<UQuestEditingStartObserver>());
		TStrongObjectPtr<UQuestEditingStartObserver> SharedRemoval(NewObject<UQuestEditingStartObserver>());
		bool bRemovedSharedFact = false;
		SharedRemoval->FirstStart = [&] { bRemovedSharedFact = true; };
		Game.Instance->GetSubsystem<USignalSubsystem>()->SubscribeMessage(AliasLive, SharedRemoval.Get(),
			&UQuestEditingStartObserver::ObserveFactRemoved, FSignalRoutingDefaults::ExactOnly);
		Observer->FirstStart = [&]
		{
			bSawFact = true;
			if (Scenario == 2) USimpleQuestBlueprintLibrary::DeactivateQuest(Game.World, Node);
			else if (bStopOnFact) USimpleQuestBlueprintLibrary::EndQuestlineRun(Game.World, Parent.Graph);
		};
		Game.Instance->GetSubsystem<USignalSubsystem>()->SubscribeMessage(Live, Observer.Get(),
			&UQuestEditingStartObserver::ObserveFact, FSignalRoutingDefaults::ExactOnly);
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Parent.Graph);
		TestTrue(TEXT("The canonical Live transition really reaches the external listener"), bSawFact);
		const int32 Expected = bStopOnFact ? 0 : 1;
		const int32 Shared = Expected + (bOtherLive ? 1 : 0);
		TestEqual(TEXT("The canonical perspective reflects the fate of the run"), Facts->GetFactValue(Live), Expected);
		TestEqual(TEXT("The shared perspective retains exactly the live placements"), Facts->GetFactValue(AliasLive), Shared);
		const UQuestObjective* Objective = USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(Game.World, Node);
		TestEqual(TEXT("The objective of this exact placement agrees with its Live fact"), Objective && Objective->GetOwningStepTag() == Node, !bStopOnFact);
		FSimpleQuestSaveSnapshot Snapshot;
		TestTrue(TEXT("The snapshot contains the same shared count after reentrant delivery"),
			USimpleQuestBlueprintLibrary::TryCaptureQuestState(Game.World, Snapshot) == EQuestSnapshotCaptureResult::Captured
			&& Snapshot.WorldFacts.FindRef(AliasLive) == Shared);
		if (bOtherLive)
		{
			TestTrue(TEXT("The other placement remains live and nobody observed a false removal"),
				Game.IsActive(*Other.Graph, TEXT("Placement.First")) && !bRemovedSharedFact);
			if (bStopOnFact)
			{
				USimpleQuestBlueprintLibrary::EndQuestlineRun(Game.World, Other.Graph);
				TestTrue(TEXT("Only ending the last placement removes the shared fact"), bRemovedSharedFact && Facts->GetFactValue(AliasLive) == 0);
			}
		}
	}
	return !HasAnyErrors();
}

class FQuestResetDuringBlock : public FAutomationTestBase
{
public:
	using FAutomationTestBase::FAutomationTestBase;
	bool RunVariant(const FString& Scenario);
};

bool FQuestResetDuringBlock::RunVariant(const FString& Scenario)
{
	using namespace QuestCompilePublicationTests;
	QuestTestFixtures::FCompileFixture Fixture(*(TEXT("/Temp/") + UniqueName()));
	Fixture.Graph->SetQuestlineID(UniqueName());
	auto* First = StartFirst(*Fixture.Graph);
	if (!First) return false;
	FQuestlineGraphCompiler Compiler;
	if (!Compiler.Compile(Fixture.Graph)) return false;
	const bool bUseGraph = Scenario == TEXT("GraphUtility");
	const FGameplayTag Work = StepTag(*Fixture.Graph, bUseGraph ? TEXT("Second") : TEXT("First"));
	if (bUseGraph)
	{
		auto& Root = *Fixture.Graph->QuestlineEdGraph;
		TArray<UQuestlineNode_Step*> Steps;
		Root.GetNodesOfClass(Steps);
		auto* Block = AddNode<UQuestlineNode_SetBlocked>(Root);
		Block->SetTargetQuestTags(FGameplayTagContainer(Work));
		Block->bAlsoDeactivateTargets = true;
		if (!Wire(EntryOf(Root), TEXT("Entered"), Steps[1], TEXT("Activate"))
			|| !Wire(First, TEXT("Any Outcome"), Block, TEXT("Enter")) || !Compiler.Compile(Fixture.Graph)) return false;
	}
	const FQuestWorld Game;
	if (!Game.World) return false;
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Fixture.Graph);
	auto* Old = USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(Game.World, Work);
	if (!Old) return false;
	UQuestObjective* Replacement = nullptr;
	TStrongObjectPtr<UQuestEditingStartObserver> Observer(NewObject<UQuestEditingStartObserver>());
	Observer->FirstStart = [&]
	{
		if (Scenario == TEXT("Ordinary")) return;
		USimpleQuestBlueprintLibrary::ResetQuestState(Game.World);
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Fixture.Graph);
		Replacement = USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(Game.World, Work);
	};
	Game.Instance->GetSubsystem<USignalSubsystem>()->SubscribeMessage(Work, Observer.Get(),
		&UQuestEditingStartObserver::ObserveBlocked, FSignalRoutingDefaults::ExactOnly);
	if (bUseGraph)
	{
		if (!Complete(Game, *Fixture.Graph, TEXT("First"), FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved")))) return false;
	}
	else USimpleQuestBlueprintLibrary::SetQuestBlocked(Game.World, Work, {}, true);
	const auto* Facts = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
	if (Scenario == TEXT("Ordinary")) return TestTrue(TEXT("Without Reset, both phases affect the original work"),
		USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(Game.World, Work) == nullptr
		&& Facts->HasFact(FQuestTagComposer::ResolveStateFactTag(Work, EQuestStateLeaf::Blocked))
		&& Facts->HasFact(FQuestTagComposer::ResolveStateFactTag(Work, EQuestStateLeaf::Deactivated)));
	return TestTrue(TEXT("The replacement objective survives the older block-and-deactivate request"),
		Replacement && Replacement != Old && USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(Game.World, Work) == Replacement
		&& Facts->GetFactValue(FQuestTagComposer::ResolveStateFactTag(Work, EQuestStateLeaf::Live)) == 1
		&& !Facts->HasFact(FQuestTagComposer::ResolveStateFactTag(Work, EQuestStateLeaf::Blocked))
		&& !Facts->HasFact(FQuestTagComposer::ResolveStateFactTag(Work, EQuestStateLeaf::Deactivated)));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResetDuringBlock_Blueprint, FQuestResetDuringBlock, "SimpleQuest.Runtime.ResetDuringBlock.Blueprint", QuestCompilePublicationTests::Flags)
bool FQuestResetDuringBlock_Blueprint::RunTest(const FString&)
{
	return RunVariant(TEXT("Blueprint"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResetDuringBlock_GraphUtility, FQuestResetDuringBlock, "SimpleQuest.Runtime.ResetDuringBlock.GraphUtility", QuestCompilePublicationTests::Flags)
bool FQuestResetDuringBlock_GraphUtility::RunTest(const FString&)
{
	return RunVariant(TEXT("GraphUtility"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestResetDuringBlock_Ordinary, FQuestResetDuringBlock, "SimpleQuest.Runtime.ResetDuringBlock.Ordinary", QuestCompilePublicationTests::Flags)
bool FQuestResetDuringBlock_Ordinary::RunTest(const FString&)
{
	return RunVariant(TEXT("Ordinary"));
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestUnblockKeepsItsSession, "SimpleQuest.Runtime.UnblockKeepsItsSession",
	QuestCompilePublicationTests::Flags)
bool FQuestUnblockKeepsItsSession::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	for (const bool bReset : {false, true})
	{
		QuestTestFixtures::FCompileFixture Fixture(*(TEXT("/Temp/") + UniqueName()));
		Fixture.Graph->SetQuestlineID(UniqueName());
		FQuestlineGraphCompiler Compiler;
		if (!StartFirst(*Fixture.Graph) || !Compiler.Compile(Fixture.Graph)) return false;
		const FQuestWorld Game;
		if (!Game.World) return false;
		const FGameplayTag Work = StepTag(*Fixture.Graph, TEXT("First"));
		const FGameplayTag Blocked = FQuestTagComposer::ResolveStateFactTag(Work, EQuestStateLeaf::Blocked);
		const auto* Facts = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
		auto* Signals = Game.Instance->GetSubsystem<USignalSubsystem>();
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Fixture.Graph);
		USimpleQuestBlueprintLibrary::SetQuestBlocked(Game.World, Work);
		if (!TestTrue(TEXT("The original step is blocked"), Facts->HasFact(Blocked))) return false;

		bool bRemoved = false;
		bool bUnblocked = false;
		TStrongObjectPtr<UQuestEditingStartObserver> Removal(NewObject<UQuestEditingStartObserver>());
		TStrongObjectPtr<UQuestEditingStartObserver> Notice(NewObject<UQuestEditingStartObserver>());
		Removal->FirstStart = [&]
		{
			bRemoved = true;
			if (!bReset) return;
			USimpleQuestBlueprintLibrary::ResetQuestState(Game.World);
			USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Fixture.Graph);
			USimpleQuestBlueprintLibrary::SetQuestBlocked(Game.World, Work);
		};
		Notice->FirstStart = [&] { bUnblocked = true; };
		Signals->SubscribeMessage(Blocked, Removal.Get(), &UQuestEditingStartObserver::ObserveFactRemoved,
			FSignalRoutingDefaults::ExactOnly);
		Signals->SubscribeMessage(Work, Notice.Get(), &UQuestEditingStartObserver::ObserveUnblocked,
			FSignalRoutingDefaults::ExactOnly);
		USimpleQuestBlueprintLibrary::ClearQuestBlocked(Game.World, Work);
		TestTrue(TEXT("The canonical Blocked removal ran the synchronous listener"), bRemoved);
		TestEqual(TEXT("The current fact represents the current run"), Facts->HasFact(Blocked), bReset);
		TestEqual(TEXT("Unblocked is emitted only for the run that owns the request"), bUnblocked, !bReset);
	}
	return !HasAnyErrors();
}

class FQuestAliasedActivationsKeepTheirSession : public FAutomationTestBase
{
public:
	using FAutomationTestBase::FAutomationTestBase;
	bool RunVariant(const FString& Scenario);
};

bool FQuestAliasedActivationsKeepTheirSession::RunVariant(const FString& Scenario)
{
	using namespace QuestCompilePublicationTests;
	QuestTestFixtures::FCompileFixture Child(*(TEXT("/Temp/") + UniqueName()));
	QuestTestFixtures::FCompileFixture A(*(TEXT("/Temp/") + UniqueName()));
	QuestTestFixtures::FCompileFixture B(*(TEXT("/Temp/") + UniqueName()));
	Child.Graph->SetQuestlineID(UniqueName());
	if (!StartFirst(*Child.Graph)) return false;
	FQuestlineGraphCompiler Compiler;
	if (!Compiler.Compile(Child.Graph)) return false;
	for (UQuestlineGraph* Parent : {A.Graph, B.Graph})
	{
		Parent->SetQuestlineID(UniqueName());
		auto& Root = *Parent->QuestlineEdGraph;
		auto* Placement = AddNode<UQuestlineNode_LinkedQuestline>(Root);
		Placement->NodeLabel = INVTEXT("Placement");
		Placement->LinkedGraph = Child.Graph;
		if (!Wire(EntryOf(Root), TEXT("Entered"), Placement, TEXT("Activate")) || !Compiler.Compile(Parent)) return false;
	}
	const FQuestWorld Game;
	if (!Game.World) return false;
	TStrongObjectPtr<UQuestEditingStartObserver> ListenerA(NewObject<UQuestEditingStartObserver>());
	TStrongObjectPtr<UQuestEditingStartObserver> ListenerB(NewObject<UQuestEditingStartObserver>());
	UQuestlineGraph* First = nullptr;
	const auto OnFirstDelivery = [&](UQuestlineGraph* Parent)
	{
		if (First) return;
		First = Parent;
		if (Scenario == TEXT("ResetFirstDelivery")) USimpleQuestBlueprintLibrary::ResetQuestState(Game.World);
		if (Scenario == TEXT("EndFirstPlacement")) USimpleQuestBlueprintLibrary::EndQuestlineRun(Game.World, Parent);
	};
	auto* Signals = Game.Instance->GetSubsystem<USignalSubsystem>();
	const auto TagA = StepTag(*A.Graph, TEXT("Placement.Second"));
	const auto TagB = StepTag(*B.Graph, TEXT("Placement.Second"));
	ListenerA->FirstStart = [&] { OnFirstDelivery(A.Graph); };
	ListenerB->FirstStart = [&] { OnFirstDelivery(B.Graph); };
	Signals->SubscribeMessage(TagA, ListenerA.Get(), &UQuestEditingStartObserver::Observe, FSignalRoutingDefaults::ExactOnly);
	Signals->SubscribeMessage(TagB, ListenerB.Get(), &UQuestEditingStartObserver::Observe, FSignalRoutingDefaults::ExactOnly);
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, A.Graph);
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, B.Graph);
	USimpleQuestBlueprintLibrary::ActivateQuest(Game.World, StepTag(*Child.Graph, TEXT("Second")));
	const auto* State = Game.Instance->GetSubsystem<UQuestStateSubsystem>();
	const auto IsExactObjectiveActive = [&](FGameplayTag Tag)
	{
		const UQuestObjective* Objective = USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(Game.World, Tag);
		return Objective && Objective->GetOwningStepTag() == Tag;
	};
	if (Scenario == TEXT("ResetFirstDelivery"))
	{
		return TestTrue(TEXT("No old destination remains live or recorded after Reset"),
			First && ListenerA->Starts + ListenerB->Starts == 1 && State->GetEntryCount(TagA) == 0 && State->GetEntryCount(TagB) == 0
			&& !IsExactObjectiveActive(TagA) && !IsExactObjectiveActive(TagB));
	}
	const int32 ExpectedLive = Scenario == TEXT("Ordinary") ? 2 : 1;
	return TestTrue(TEXT("End of one root leaves delivery to the other accepted placement intact"),
		ListenerA->Starts == 1 && ListenerB->Starts == 1 && State->GetEntryCount(TagA) + State->GetEntryCount(TagB) >= ExpectedLive
		&& int32(IsExactObjectiveActive(TagA)) + int32(IsExactObjectiveActive(TagB)) == ExpectedLive);
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestAliasedActivationsKeepTheirSession_EndFirstPlacement, FQuestAliasedActivationsKeepTheirSession, "SimpleQuest.Runtime.AliasedActivationsKeepTheirSession.EndFirstPlacement", QuestCompilePublicationTests::Flags)
bool FQuestAliasedActivationsKeepTheirSession_EndFirstPlacement::RunTest(const FString&)
{
	return RunVariant(TEXT("EndFirstPlacement"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestAliasedActivationsKeepTheirSession_Ordinary, FQuestAliasedActivationsKeepTheirSession, "SimpleQuest.Runtime.AliasedActivationsKeepTheirSession.Ordinary", QuestCompilePublicationTests::Flags)
bool FQuestAliasedActivationsKeepTheirSession_Ordinary::RunTest(const FString&)
{
	return RunVariant(TEXT("Ordinary"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestAliasedActivationsKeepTheirSession_ResetFirstDelivery, FQuestAliasedActivationsKeepTheirSession, "SimpleQuest.Runtime.AliasedActivationsKeepTheirSession.ResetFirstDelivery", QuestCompilePublicationTests::Flags)
bool FQuestAliasedActivationsKeepTheirSession_ResetFirstDelivery::RunTest(const FString&)
{
	return RunVariant(TEXT("ResetFirstDelivery"));
}

class FQuestGiveKeepsItsSession : public FAutomationTestBase
{
public:
	using FAutomationTestBase::FAutomationTestBase;
	bool RunVariant(const FString& Scenario, bool bReplay = false);
};

bool FQuestGiveKeepsItsSession::RunVariant(const FString& Scenario, bool bReplay)
{
	using namespace QuestCompilePublicationTests;
	const bool bCancelOther = Scenario == TEXT("CancelOtherPlacement");
	const bool bTwoPlacements = bCancelOther || Scenario == TEXT("ResetBetweenPlacements") || Scenario == TEXT("EndFirstPlacement");
	const bool bReset = Scenario.StartsWith(TEXT("Reset"));
	QuestTestFixtures::FCompileFixture Child(*(TEXT("/Temp/") + UniqueName()));
	QuestTestFixtures::FCompileFixture A(*(TEXT("/Temp/") + UniqueName()));
	QuestTestFixtures::FCompileFixture B(*(TEXT("/Temp/") + UniqueName()));
	AssignMissingPlacementIds(*Child.Graph);
	Child.Graph->SetQuestlineID(UniqueName());
	FQuestlineGraphCompiler Compiler;
	if (!StartFirst(*Child.Graph) || !Compiler.Compile(Child.Graph)) return false;
	const FGameplayTag Offered = StepTag(*Child.Graph, TEXT("First"));
	TArray<TPair<UQuestlineGraph*, FGameplayTag>> Placements;
	if (bTwoPlacements)
	{
		for (UQuestlineGraph* Parent : {A.Graph, B.Graph})
		{
			Parent->SetQuestlineID(UniqueName());
			if (bReplay) SetReplay(*Parent, true);
			auto& Root = *Parent->QuestlineEdGraph;
			auto* Placement = AddNode<UQuestlineNode_LinkedQuestline>(Root);
			Placement->NodeLabel = INVTEXT("Placement");
			Placement->LinkedGraph = Child.Graph;
			if (!Wire(EntryOf(Root), TEXT("Entered"), Placement, TEXT("Activate")) || !Compiler.Compile(Parent)) return false;
			Placements.Emplace(Parent, StepTag(*Parent, TEXT("Placement.First")));
		}
	}
	else Placements.Emplace(Child.Graph, Offered);

	const FQuestWorld Game;
	if (!Game.World) return false;
	AActor* Owner = Game.World->SpawnActor<AActor>();
	if (!Owner) return false;
	auto* Giver = NewObject<UQuestGiverComponent>(Owner);
	Giver->AddTagsToGive(FGameplayTagContainer(Offered));
	Owner->AddInstanceComponent(Giver);
	Giver->RegisterComponent();
	if (!Giver->HasBeenInitialized()) static_cast<UActorComponent*>(Giver)->InitializeComponent();
	if (!Owner->HasActorBegunPlay()) Owner->DispatchBeginPlay();
	Game.World->GetTimerManager().Tick(0.01f);

	auto* Signals = Game.Instance->GetSubsystem<USignalSubsystem>();
	const auto* WorldState = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
	const auto* QuestState = Game.Instance->GetSubsystem<UQuestStateSubsystem>();
	if (Scenario == TEXT("Cancel") || Scenario == TEXT("CancelOnActivated"))
	{
		TStrongObjectPtr<UQuestEditingStartObserver> Observer(NewObject<UQuestEditingStartObserver>());
		bool bCancelled = false;
		auto Cancel = [&]
		{
			bCancelled = WorldState->HasFact(FQuestTagComposer::ResolveStateFactTag(Offered, EQuestStateLeaf::PendingGiver));
			USimpleQuestBlueprintLibrary::DeactivateQuest(Game.World, Offered);
		};
		if (Scenario == TEXT("CancelOnActivated"))
		{
			Observer->OnAvailability = Cancel;
			Giver->OnGiveAvailabilityChanged.AddDynamic(Observer.Get(), &UQuestEditingStartObserver::OnOffersChanged);
		}
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Child.Graph);
		Observer->OnAvailability = nullptr;
		Giver->OnGiveAvailabilityChanged.RemoveDynamic(Observer.Get(), &UQuestEditingStartObserver::OnOffersChanged);
		if (Scenario == TEXT("Cancel")) Cancel();
		TestTrue(TEXT("A pending offer existed when the designer cancelled it"), bCancelled);
		TestFalse(TEXT("No availability remains after cancellation"), Giver->IsQuestEnabled(Offered));
		FSimpleQuestSaveSnapshot Saved;
		if (!TestEqual(TEXT("Cancellation settled"), USimpleQuestBlueprintLibrary::TryCaptureQuestState(Game.World, Saved),
			EQuestSnapshotCaptureResult::Captured)) return false;
		TestFalse(TEXT("Cancellation releases the last pending child in the captured root"),
			Saved.WorldFacts.Contains(FQuestTagComposer::ResolveStateFactTag(Child.Graph->GetIdentityTag(), EQuestStateLeaf::Live)));
		return !HasAnyErrors();
	}
	UQuestlineGraph* First = nullptr;
	TArray<TStrongObjectPtr<UQuestEditingStartObserver>> Listeners;
	for (const auto& [Graph, Tag] : Placements)
	{
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Graph);
		const auto Pending = FQuestTagComposer::ResolveStateFactTag(Tag, EQuestStateLeaf::PendingGiver);
		if (!TestTrue(TEXT("A registered giver leaves this exact placement waiting"), WorldState->HasFact(Pending))) return false;
		auto& Listener = Listeners.Emplace_GetRef(NewObject<UQuestEditingStartObserver>());
		Listener->FirstStart = [&, Graph]
		{
			if (First) return;
			First = Graph;
			if (bReset) USimpleQuestBlueprintLibrary::ResetQuestState(Game.World);
			else if (bCancelOther)
				USimpleQuestBlueprintLibrary::DeactivateQuest(Game.World, Placements[Graph == A.Graph ? 1 : 0].Value);
			else if (bTwoPlacements) USimpleQuestBlueprintLibrary::EndQuestlineRun(Game.World, Graph);
		};
		Signals->SubscribeMessage(Pending, Listener.Get(), &UQuestEditingStartObserver::ObserveFactRemoved,
			FSignalRoutingDefaults::ExactOnly);
	}
	if (Scenario == TEXT("ReofferDuringDeactivation"))
	{
		if (!TestTrue(TEXT("The first offer reached the initialized giver"), Giver->IsQuestEnabled(Offered))) return false;
		Listeners[0]->FirstStart = [&] { USimpleQuestBlueprintLibrary::ActivateQuest(Game.World, Offered); };
		USimpleQuestBlueprintLibrary::DeactivateQuest(Game.World, Offered);
		TestTrue(TEXT("The callback created a new pending offer"),
			WorldState->HasFact(FQuestTagComposer::ResolveStateFactTag(Offered, EQuestStateLeaf::PendingGiver)));
		TestFalse(TEXT("The old removal cannot mark a new offer deactivated"),
			WorldState->HasFact(FQuestTagComposer::ResolveStateFactTag(Offered, EQuestStateLeaf::Deactivated)));
		return TestTrue(TEXT("The new offer stays enabled"), Giver->IsQuestEnabled(Offered));
	}
	FQuestObjectiveActivationParams Params;
	Params.Instigator = Owner;
	USimpleQuestBlueprintLibrary::GiveQuest(Game.World, Offered, Params);
	TestNotNull(TEXT("The public give triggered a canonical PendingGiver removal"), First);
	FSimpleQuestSaveSnapshot Snapshot;
	if (!TestEqual(TEXT("The world can be captured after the accepted request returns"),
		USimpleQuestBlueprintLibrary::TryCaptureQuestState(Game.World, Snapshot), EQuestSnapshotCaptureResult::Captured)) return false;
	for (const auto& [Graph, Tag] : Placements)
	{
		const bool bExpected = !bReset && (!bTwoPlacements || (bCancelOther ? Graph == First : Graph != First));
		const UQuestObjective* Objective = USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(Game.World, Tag);
		TestEqual(TEXT("Only an accepted current placement owns an objective"), Objective && Objective->GetOwningStepTag() == Tag, bExpected);
		TestEqual(TEXT("No superseded request writes a new Entry"), QuestState->GetEntryCount(Tag), bExpected ? 1 : 0);
		for (const EQuestStateLeaf Leaf : {EQuestStateLeaf::PendingGiver, EQuestStateLeaf::Live, EQuestStateLeaf::Started})
		{
			const int32 Expected = bExpected && Leaf != EQuestStateLeaf::PendingGiver ? 1 : 0;
			const FGameplayTag Fact = FQuestTagComposer::ResolveStateFactTag(Tag, Leaf);
			TestEqual(TEXT("The captured placement contains exactly the accepted lifecycle facts"), Snapshot.WorldFacts.FindRef(Fact), Expected);
		}
	}
	if (Scenario != TEXT("EndFirstPlacement") || !First) return !HasAnyErrors();

	using API = USimpleQuestBlueprintLibrary;
	auto Live = [](FGameplayTag Tag) { return FQuestTagComposer::ResolveStateFactTag(Tag, EQuestStateLeaf::Live); };
	auto CheckRun = [&](UQuestlineGraph* Graph, int32 Active, const TCHAR* Phase)
	{
		for (const auto Tag : {Graph->GetIdentityTag(), StepTag(*Graph, TEXT("Placement")), StepTag(*Graph, TEXT("Placement.First"))})
		{
			const FString Label = FString::Printf(TEXT("%s / %s"), Phase, *Tag.ToString());
			TestEqual(Label + TEXT(" in world"), WorldState->GetFactValue(Live(Tag)), Active);
			TestEqual(Label + TEXT(" in snapshot"), Snapshot.WorldFacts.FindRef(Live(Tag)), Active);
		}
	};
	UQuestlineGraph* Other = First == A.Graph ? B.Graph : A.Graph;
	CheckRun(First, 0, TEXT("Stopped during give"));
	CheckRun(Other, 1, TEXT("Independent placement"));
	if (!bReplay) return !HasAnyErrors();

	auto Capture = [&]()
	{
		return TestEqual(TEXT("Capture after transition"), API::TryCaptureQuestState(Game.World, Snapshot),
			EQuestSnapshotCaptureResult::Captured);
	};
	auto Restore = [&](const FSimpleQuestSaveSnapshot& Saved)
	{
		API::ResetQuestState(Game.World);
		if (!TestTrue(TEXT("Apply snapshot"), API::TryApplyQuestSnapshot(Game.World, Saved, false))) return false;
		API::RestoreQuestGraphs(Game.World);
		FString Failure;
		return TestTrue(TEXT("Restore completed"), API::IsQuestRestoreComplete(Game.World, Failure)) && Capture();
	};
	const FSimpleQuestSaveSnapshot Original = Snapshot;
	if (!Restore(Original)) return false;
	CheckRun(First, 0, TEXT("Restored stopped run"));
	CheckRun(Other, 1, TEXT("Restored other run"));

	// Older snapshots could retain this derived contribution on both the wrapper and its linked identity.
	FSimpleQuestSaveSnapshot Stale = Original;
	const auto Shared = Live(Child.Graph->GetIdentityTag());
	Stale.WorldFacts.Add(Live(StepTag(*First, TEXT("Placement"))), 1);
	Stale.WorldFacts.Add(Shared, 2);
	if (!Restore(Stale)) return false;
	CheckRun(First, 0, TEXT("Recovered stopped run"));
	CheckRun(Other, 1, TEXT("Recovered other run"));
	TestEqual(TEXT("Only the surviving placement contributes to the shared identity"), WorldState->GetFactValue(Shared), 1);

	// A second give by the shared name is only possible once the other copy has stopped.
	API::EndQuestlineRun(Game.World, Other);
	TestEqual(TEXT("Shared identity released"), WorldState->GetFactValue(Shared), 0);
	API::StartQuestline(Game.World, First);
	const auto Step = StepTag(*First, TEXT("Placement.First"));
	TestTrue(TEXT("Replay offers the step again"), WorldState->HasFact(FQuestTagComposer::ResolveStateFactTag(Step, EQuestStateLeaf::PendingGiver)));
	API::GiveQuest(Game.World, Offered, Params);
	if (!Capture()) return false;
	CheckRun(First, 1, TEXT("Replay owns one contribution"));
	CheckRun(Other, 0, TEXT("Sibling stays stopped"));
	TestEqual(TEXT("One accepted entry after replay"), QuestState->GetEntryCount(Step), 1);
	API::EndQuestlineRun(Game.World, First);
	if (!Capture()) return false;
	CheckRun(First, 0, TEXT("Replay stopped normally"));
	TestEqual(TEXT("No orphaned shared contribution"), Snapshot.WorldFacts.FindRef(Shared), 0);
	TestTrue(TEXT("Stopping preserves history"), WorldState->HasFact(FQuestTagComposer::ResolveStateFactTag(First->GetIdentityTag(), EQuestStateLeaf::Started)));
	return !HasAnyErrors();
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestGiveKeepsItsSession_Cancel, FQuestGiveKeepsItsSession, "SimpleQuest.Runtime.GiveKeepsItsSession.Cancel", QuestCompilePublicationTests::Flags)
bool FQuestGiveKeepsItsSession_Cancel::RunTest(const FString&)
{
	return RunVariant(TEXT("Cancel"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestGiveKeepsItsSession_CancelOnActivated, FQuestGiveKeepsItsSession, "SimpleQuest.Runtime.GiveKeepsItsSession.CancelOnActivated", QuestCompilePublicationTests::Flags)
bool FQuestGiveKeepsItsSession_CancelOnActivated::RunTest(const FString&)
{
	return RunVariant(TEXT("CancelOnActivated"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestGiveKeepsItsSession_CancelOtherPlacement, FQuestGiveKeepsItsSession, "SimpleQuest.Runtime.GiveKeepsItsSession.CancelOtherPlacement", QuestCompilePublicationTests::Flags)
bool FQuestGiveKeepsItsSession_CancelOtherPlacement::RunTest(const FString&)
{
	return RunVariant(TEXT("CancelOtherPlacement"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestGiveKeepsItsSession_EndFirstPlacement, FQuestGiveKeepsItsSession, "SimpleQuest.Runtime.GiveKeepsItsSession.EndFirstPlacement", QuestCompilePublicationTests::Flags)
bool FQuestGiveKeepsItsSession_EndFirstPlacement::RunTest(const FString&)
{
	const bool bDefault = RunVariant(TEXT("EndFirstPlacement"));
	return RunVariant(TEXT("EndFirstPlacement"), true) && bDefault;
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestGiveKeepsItsSession_Ordinary, FQuestGiveKeepsItsSession, "SimpleQuest.Runtime.GiveKeepsItsSession.Ordinary", QuestCompilePublicationTests::Flags)
bool FQuestGiveKeepsItsSession_Ordinary::RunTest(const FString&)
{
	return RunVariant(TEXT("Ordinary"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestGiveKeepsItsSession_ReofferDuringDeactivation, FQuestGiveKeepsItsSession, "SimpleQuest.Runtime.GiveKeepsItsSession.ReofferDuringDeactivation", QuestCompilePublicationTests::Flags)
bool FQuestGiveKeepsItsSession_ReofferDuringDeactivation::RunTest(const FString&)
{
	return RunVariant(TEXT("ReofferDuringDeactivation"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestGiveKeepsItsSession_ResetBetweenPlacements, FQuestGiveKeepsItsSession, "SimpleQuest.Runtime.GiveKeepsItsSession.ResetBetweenPlacements", QuestCompilePublicationTests::Flags)
bool FQuestGiveKeepsItsSession_ResetBetweenPlacements::RunTest(const FString&)
{
	return RunVariant(TEXT("ResetBetweenPlacements"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestGiveKeepsItsSession_ResetFromPendingRemoval, FQuestGiveKeepsItsSession, "SimpleQuest.Runtime.GiveKeepsItsSession.ResetFromPendingRemoval", QuestCompilePublicationTests::Flags)
bool FQuestGiveKeepsItsSession_ResetFromPendingRemoval::RunTest(const FString&)
{
	return RunVariant(TEXT("ResetFromPendingRemoval"));
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestSnapshotReplacementTest, "SimpleQuest.Save.Restore.ReplacedFromActivation",
	QuestCompilePublicationTests::Flags)
bool FQuestSnapshotReplacementTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	FCountingGraph Setup;
	if (!Setup.Build(UQuestEditingObjectiveProbe::StaticClass())) return false;
	auto& Source = Setup.Source;
	const FQuestWorld Game;
	const auto Live = [&] { return Cast<UQuestEditingObjectiveProbe>(USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(
		Game.World, StepTag(*Source.Graph, TEXT("First")))); };
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Source.Graph);
	if (!Live() || !TestEqual(TEXT("Three interactions are required"), Live()->GetMaxElements(), 3)) return false;
	Live()->SetCurrentElements(1);
	const auto One = USimpleQuestBlueprintLibrary::CaptureQuestState(Game.World);
	Live()->SetCurrentElements(2);
	const auto Two = USimpleQuestBlueprintLibrary::CaptureQuestState(Game.World);
	const auto HasProgress = [](const FSimpleQuestSaveSnapshot& Snapshot, int32 Value)
	{
		return Snapshot.ObjectiveStates.Num() == 1 && Snapshot.ObjectiveStates.CreateConstIterator().Value().CurrentElements == Value;
	};
	if (!TestTrue(TEXT("Both input snapshots have saved progress for the same placement"),
		HasProgress(One, 1) && HasProgress(Two, 2) && Two.ObjectiveStates.Contains(One.ObjectiveStates.CreateConstIterator().Key()))) return false;
	bool bReplaced = false;
	UQuestEditingObjectiveProbe::OnNextRestore = [&]
	{
		bReplaced = USimpleQuestBlueprintLibrary::TryApplyQuestSnapshot(Game.World, Two);
	};
	ON_SCOPE_EXIT { UQuestEditingObjectiveProbe::OnNextRestore = nullptr; };
	USimpleQuestBlueprintLibrary::RestoreQuestState(Game.World, One);
	if (!TestTrue(TEXT("A second snapshot was accepted from the first restore"), bReplaced)) return false;
	USimpleQuestBlueprintLibrary::RestoreQuestGraphs(Game.World);
	if (!TestNotNull(TEXT("The second objective was rebuilt"), Live())) return false;
	TestEqual(TEXT("The second snapshot owns its progress"), Live()->GetCurrentElements(), 2);
	FSimpleQuestSaveSnapshot Out;
	TestEqual(TEXT("The complete replacement is writable"), USimpleQuestBlueprintLibrary::TryCaptureQuestState(Game.World, Out),
		EQuestSnapshotCaptureResult::Captured);
	if (!TestTrue(TEXT("The next save still contains two interactions"), HasProgress(Out, 2))) return false;

	// Same session and graph, different activation. An old checkpoint cannot leak into a new objective.
	TWeakObjectPtr<UQuestObjective> Replaced;
	UQuestEditingObjectiveProbe::OnNextRestore = [&]
	{
		const auto Tag = StepTag(*Source.Graph, TEXT("First"));
		Replaced = Live();
		USimpleQuestBlueprintLibrary::DeactivateQuest(Game.World, Tag);
		USimpleQuestBlueprintLibrary::ActivateQuest(Game.World, Tag);
	};
	USimpleQuestBlueprintLibrary::RestoreQuestState(Game.World, Two);
	if (!TestTrue(TEXT("The callback restarted the same step"), Live() && Replaced.IsValid() && Live() != Replaced.Get())) return false;
	return TestEqual(TEXT("The new activation starts with its own count"), Live()->GetCurrentElements(), 0);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestRestoreObligationsTest, "SimpleQuest.Save.Restore.RequiredData",
	QuestCompilePublicationTests::Flags)
bool FQuestRestoreObligationsTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	FCountingGraph Setup;
	if (!Setup.Build()) return false;
	auto& Source = Setup.Source;
	const FQuestWorld Game;
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Source.Graph);
	const FGameplayTag Tag = StepTag(*Source.Graph, TEXT("First"));
	const auto Saved = USimpleQuestBlueprintLibrary::CaptureQuestState(Game.World);
	FSimpleQuestSaveSnapshot Partial;
	// A real, loadable package with the wrong class cannot supply a questline.
	const FSoftObjectPath Unavailable(UObject::StaticClass());
	const FScopedCVar<int32> ImmediateCompletion(TEXT("s.StreamableDelegateDelayFrames"), 0);
	auto Mixed = Saved;
	Mixed.ActiveGraphs.Add(Unavailable);
	AddExpectedMessagePlain(TEXT("could not load graph '/Script/CoreUObject.Object'"), EAutomationExpectedMessageFlags::Contains, 1);
	AddExpectedMessagePlain(TEXT("Could not restore questline '/Script/CoreUObject.Object'"), EAutomationExpectedMessageFlags::Contains, 1);
	USimpleQuestBlueprintLibrary::ApplyQuestSnapshot(Game.World, Mixed);
	USimpleQuestBlueprintLibrary::RestoreQuestline(Game.World, TSoftObjectPtr<UQuestlineGraph>(Unavailable));
	FlushAsyncLoading();
	TestEqual(TEXT("The missing manual root blocks writes"),
		USimpleQuestBlueprintLibrary::TryCaptureQuestState(Game.World, Partial), EQuestSnapshotCaptureResult::Unavailable);
	USimpleQuestBlueprintLibrary::RestoreQuestGraphs(Game.World);
	TestTrue(TEXT("The other root did load"), Game.IsActive(*Source.Graph, TEXT("First")));
	TestEqual(TEXT("A successful batch cannot forgive the failed root"),
		USimpleQuestBlueprintLibrary::TryCaptureQuestState(Game.World, Partial), EQuestSnapshotCaptureResult::Unavailable);

	USimpleQuestBlueprintLibrary::ApplyQuestSnapshot(Game.World, Mixed);
	TestEqual(TEXT("An outstanding batch is busy"), USimpleQuestBlueprintLibrary::TryCaptureQuestState(Game.World, Partial),
		EQuestSnapshotCaptureResult::Busy);
	USimpleQuestBlueprintLibrary::RestoreQuestGraphs(Game.World);
	FlushAsyncLoading();
	USimpleQuestBlueprintLibrary::RestoreQuestline(Game.World, Source.Graph);
	TestEqual(TEXT("A successful manual retry cannot forgive another failed root"),
		USimpleQuestBlueprintLibrary::TryCaptureQuestState(Game.World, Partial), EQuestSnapshotCaptureResult::Unavailable);

	// Remove the dependency after compilation, as on a machine without the objective's package.
	auto* Published = Source.Graph->GetCompiledNodes().FindRef(Tag.GetTagName()).Get();
	if (!TestNotNull(TEXT("The saved step is still in the graph"), Published)) return false;
	auto* Type = FindFProperty<FSoftClassProperty>(Published->GetClass(), TEXT("QuestObjective"));
	if (!Type) return false;
	auto& Objective = *Type->ContainerPtrToValuePtr<TSoftClassPtr<UQuestObjective>>(Published);
	const auto ValidClass = Objective;
	Objective.Reset();
	AddExpectedMessagePlain(FString::Printf(TEXT("Cannot restore live objective '%s'"), *Tag.ToString()), EAutomationExpectedMessageFlags::Contains, 1);
	USimpleQuestBlueprintLibrary::RestoreQuestState(Game.World, Saved);
	TestFalse(TEXT("The missing class left the objective unavailable"), Game.IsActive(*Source.Graph, TEXT("First")));
	FCountingGraph Unrelated;
	if (!Unrelated.Build()) return false;
	TestNull(TEXT("Failed restoration blocks gameplay from another graph"), Unrelated.Start(Game));
	TestEqual(TEXT("A missing live objective blocks capture"),
		USimpleQuestBlueprintLibrary::TryCaptureQuestState(Game.World, Partial), EQuestSnapshotCaptureResult::Unavailable);
	Objective = ValidClass;
	USimpleQuestBlueprintLibrary::RestoreQuestState(Game.World, Saved);
	TestTrue(TEXT("A fresh restore recovers the objective"), Game.IsActive(*Source.Graph, TEXT("First")));
	return TestEqual(TEXT("A fresh successful restore permits saving"),
		USimpleQuestBlueprintLibrary::TryCaptureQuestState(Game.World, Partial), EQuestSnapshotCaptureResult::Captured);
}

class FQuestTriggerSessionTest : public FAutomationTestBase
{
public:
	using FAutomationTestBase::FAutomationTestBase;
	bool RunVariant(const FString& Scenario);
};

bool FQuestTriggerSessionTest::RunVariant(const FString& Scenario)
{
	using namespace QuestCompilePublicationTests;
	FCountingGraph Setup;
	if (!Setup.Build(UQuestEditingObjectiveProbe::StaticClass())) return false;
	auto& Source = Setup.Source;
	const FQuestWorld Game;
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Source.Graph);
	const auto Tag = StepTag(*Source.Graph, TEXT("First"));
	auto* Signals = Game.Instance->GetSubsystem<USignalSubsystem>();
	const TStrongObjectPtr<UQuestEditingStartObserver> Observer(NewObject<UQuestEditingStartObserver>());
	// Signal dispatch deduplicates by listener and handler. Observe each message independently.
	const TStrongObjectPtr<UQuestEditingStartObserver> Deactivations(NewObject<UQuestEditingStartObserver>());
	const auto Count = &UQuestEditingStartObserver::CountFeedback;
	bool bReset = false;
	const auto Reset = [&] { bReset = true; USimpleQuestBlueprintLibrary::ResetQuestState(Game.World); };
	if (Scenario == TEXT("ResetOnProgress"))
	{
		const TStrongObjectPtr<UQuestEditingProgressObserver> Progress(NewObject<UQuestEditingProgressObserver>());
		Signals->SubscribeRawMessage<FQuestTriggerResponseEvent>(Tag, Observer.Get(), Count);
		Signals->SubscribeMessage(Tag, Progress.Get(), &UQuestEditingProgressObserver::Observe, FSignalRoutingDefaults::ExactOnly);
		auto* Probe = Cast<UQuestEditingObjectiveProbe>(USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(Game.World, Tag));
		if (!Probe) return false;
		TStrongObjectPtr<UQuestEditingObjectiveProbe> Previous(Probe);
		Progress->Watch(*Probe);
		// An observer of the old activation cannot resolve a new one under the same tag.
		const auto Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
		int32 DirectWrites = 0;
		Progress->OnDirect = [&]
		{
			USimpleQuestBlueprintLibrary::ResolveQuest(Game.World, Tag, Solved);
			if (auto* Replacement = Setup.Get(Game); Replacement && Replacement != Probe)
			{
				Replacement->SetCurrentElements(++DirectWrites);
			}
		};
		Progress->OnProgress = [&] { Reset(); USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Source.Graph); };
		Probe->SetCurrentElements(1);
		Progress->OnProgress = nullptr;
		TestEqual(TEXT("The original progress reaches its direct observer across Reset"), Progress->DirectProgress, 1);
		auto* Current = Setup.Get(Game);
		if (!TestTrue(TEXT("New activation owns a distinct objective"), Previous->IsReleased() && Current && Current != Probe)) return false;
		TStrongObjectPtr<UQuestEditingProgressObserver> Next(NewObject<UQuestEditingProgressObserver>());
		Next->Watch(*Current);
		Signals->SubscribeRawMessage<FQuestTriggerDeactivatedEvent>(Tag, Deactivations.Get(), Count);
		Previous->PublishObservations(Solved);
		Progress->OnDirect = nullptr;
		TestEqual(TEXT("Both old progress callbacks attempted a direct write to the replacement"), DirectWrites, 2);
		TestEqual(TEXT("Direct progress delivered once per report"), Progress->DirectProgress, 2);
		TestEqual(TEXT("Direct refusal"), Progress->Refusals, 1);
		TestEqual(TEXT("Direct deactivation"), Progress->Deactivations, 1);
		TestEqual(TEXT("Direct satisfaction"), Progress->Satisfied, 1);
		TestEqual(TEXT("No message on the replacement"), Next->DirectProgress + Next->Refusals + Next->Deactivations + Next->Satisfied, 0);
		TestEqual(TEXT("Only live progress reaches the manager"), Progress->Reports, 1);
		TestTrue(TEXT("The replacement stays at its starting count"), Setup.Get(Game) == Current && Current->GetCurrentElements() == 0);
		TestEqual(TEXT("No new outcome"), Game.Instance->GetSubsystem<UQuestStateSubsystem>()->GetResolutionCount(Tag), 0);
	}
	else if (Scenario == TEXT("ResetOnTrigger"))
	{
		const auto Second = StepTag(*Source.Graph, TEXT("Second"));
		USimpleQuestBlueprintLibrary::SetQuestBlocked(Game.World, Second, FQuestEventPayload{}, true);
		Signals->SubscribeRawMessage<FQuestProgressRefusedEvent>(Second, Observer.Get(), Count);
		auto* Probe = Cast<UQuestEditingObjectiveProbe>(USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(Game.World, Tag));
		if (!Probe) return false;
		FGameplayTagContainer Both(Tag);
		Both.AddTag(Second);
		auto* Trigger = SpawnTrigger(*Game.World, Both);
		Trigger->SendTriggerEvent();
		if (!TestEqual(TEXT("A control fire reports the second step's blocker"), Observer->TriggerFeedback, 1)) return false;
		Observer->TriggerFeedback = 0;
		Probe->OnTriggered = Reset;
		Trigger->SendTriggerEvent();
	}
	else
	{
		Signals->SubscribeRawMessage<FQuestTriggerResponseEvent>(Tag, Observer.Get(), Count);
		Signals->SubscribeRawMessage<FQuestTriggerDeactivatedEvent>(Tag, Deactivations.Get(), Count);
		Signals->SubscribeMessage(Tag, Observer.Get(), &UQuestEditingStartObserver::ObserveEnded, FSignalRoutingDefaults::ExactOnly);
		if (Scenario == TEXT("ResetOnEnd")) Observer->FirstStart = Reset;
		if (!Complete(Game, *Source.Graph, TEXT("First"), FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved")))) return false;
	}
	const bool bControl = Scenario == TEXT("Complete");
	return TestEqual(TEXT("The callback actually replaced the session"), bReset, !bControl)
		&& TestEqual(TEXT("Only the original session may receive follow-up feedback"), Observer->TriggerFeedback, bControl ? 1 : 0)
		&& TestEqual(TEXT("Only the original session may receive deactivation"), Deactivations->TriggerFeedback, bControl ? 1 : 0);
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestTriggerSessionTest_Complete, FQuestTriggerSessionTest, "SimpleQuest.Runtime.Trigger.SessionBoundary.Complete", QuestCompilePublicationTests::Flags)
bool FQuestTriggerSessionTest_Complete::RunTest(const FString&)
{
	return RunVariant(TEXT("Complete"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestTriggerSessionTest_ResetOnEnd, FQuestTriggerSessionTest, "SimpleQuest.Runtime.Trigger.SessionBoundary.ResetOnEnd", QuestCompilePublicationTests::Flags)
bool FQuestTriggerSessionTest_ResetOnEnd::RunTest(const FString&)
{
	return RunVariant(TEXT("ResetOnEnd"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestTriggerSessionTest_ResetOnProgress, FQuestTriggerSessionTest, "SimpleQuest.Runtime.Trigger.SessionBoundary.ResetOnProgress", QuestCompilePublicationTests::Flags)
bool FQuestTriggerSessionTest_ResetOnProgress::RunTest(const FString&)
{
	return RunVariant(TEXT("ResetOnProgress"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestTriggerSessionTest_ResetOnTrigger, FQuestTriggerSessionTest, "SimpleQuest.Runtime.Trigger.SessionBoundary.ResetOnTrigger", QuestCompilePublicationTests::Flags)
bool FQuestTriggerSessionTest_ResetOnTrigger::RunTest(const FString&)
{
	return RunVariant(TEXT("ResetOnTrigger"));
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestPlacementResume, "SimpleQuest.Save.Schema.PlacementResume", QuestCompilePublicationTests::Flags)
bool FQuestPlacementResume::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FPlacementGraphs Layout;
	if (!Layout.Build(true)) return false;
	auto& [Child,Left,Right] = Layout;
	const auto First = StepTag(*Child.Graph, TEXT("First"));
	const auto Second = StepTag(*Child.Graph, TEXT("Second"));
	const auto Outcome = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	auto* Type = FindObject<UClass>(nullptr, TEXT("/Script/SimpleQuest.QuickStartSaveGame"));
	const auto* Field = Type ? FindFProperty<FStructProperty>(Type, TEXT("Snapshot")) : nullptr;
	if (!Field || Field->Struct != FSimpleQuestSaveSnapshot::StaticStruct()) return false;
	for (int Mode : {0,1,2})
	{
		const FQuestWorld Game;
		const auto Parents = [&]
		{
			API::StartQuestline(Game.World, Left.Graph);
			API::StartQuestline(Game.World, Right.Graph);
		};
		if (Mode == 2) Parents();
		API::StartQuestline(Game.World, Child.Graph);
		auto* Original = API::GetActiveObjectiveForTag(Game.World, First);
		if (!TestTrue(TEXT("Completion targets the standalone step"), Original && Original->GetOwningStepTag() == First)) continue;
		if (Mode == 1) Parents();
		const auto Before = API::CaptureQuestState(Game.World);
		if (!TestTrue(TEXT("Standalone starts"), CompleteInstance(Original, Outcome))) continue;
		const auto Check = [&](const FQuestWorld& Session, FSimpleQuestSaveSnapshot& Data)
		{
			if (!TestEqual(TEXT("Strict placement snapshot"), API::TryCaptureWithoutAdvancing(Session.World, Data), EQuestSnapshotCaptureResult::Captured)) return false;
			TestEqual(TEXT("No phantom step"), Data.RequiredPlacements.Num(), Mode ? 3 : 1);
			for (UQuestlineGraph* Graph : {Child.Graph,Left.Graph,Right.Graph})
			{
				if (!Mode && Graph != Child.Graph) continue;
				const auto Route = Graph == Child.Graph ? Second : StepTag(*Graph, TEXT("Placement.First"));
				auto* Node = Graph->GetCompiledNodes().FindRef(Route.GetTagName()).Get();
				bool Found = false;
				for (const auto& Pair : Data.RequiredPlacements)
				{
					const auto& Work = Pair.Value;
					Found |= Node && Work.bLive && Work.Root == FSoftObjectPath(Graph) && Work.Route == Route.GetTagName() && Work.Placement == Node->GetQuestGuid();
				}
				TestTrue(FString(TEXT("Correct owner of ")) + Route.ToString(), Found);
				auto* Objective = API::GetActiveObjectiveForTag(Session.World, Route);
				TestTrue(TEXT("The expected objective has that contextual tag"), Objective && Objective->GetOwningStepTag() == Route);
			}
			return true;
		};
		auto* Save = UGameplayStatics::CreateSaveGameObject(Type);
		auto& Data = *Field->ContainerPtrToValuePtr<FSimpleQuestSaveSnapshot>(Save);
		TArray<uint8> Bytes;
		if (!Check(Game, Data) || !UGameplayStatics::SaveGameToMemory(Save, Bytes)) return false;
		auto* Loaded = UGameplayStatics::LoadGameFromMemory(Bytes);
		if (!Loaded || !Loaded->IsA(Type)) return false;
		const FQuestWorld Next;
		if (!RestoreChecked(*this, Next.World, *Field->ContainerPtrToValuePtr<FSimpleQuestSaveSnapshot>(Loaded))) continue;
		FSimpleQuestSaveSnapshot Recaptured;
		if (!Check(Next, Recaptured) || !Mode) continue;
		API::EndQuestlineRun(Next.World, Child.Graph);
		const auto Local = StepTag(*Left.Graph, TEXT("Placement.First"));
		auto* A = Cast<UQuestEditingObjectiveProbe>(API::GetActiveObjectiveForTag(Next.World, Local));
		auto* B = Cast<UQuestEditingObjectiveProbe>(API::GetActiveObjectiveForTag(Next.World, StepTag(*Right.Graph, TEXT("Placement.First"))));
		if (!TestTrue(TEXT("Linked waits survive"), A && B && A != B)) continue;
		SpawnTrigger(*Next.World, FGameplayTagContainer(Local))->SendTriggerEvent();
		TestTrue(TEXT("Only addressed sibling advances"), A->Triggers == 1 && B->Triggers == 0);
		if (Mode == 1)
		{
			for (const auto& Entry : Before.RequiredPlacements)
				if (Entry.Value.Route == First.GetTagName()) Data.RequiredPlacements.Add(Entry.Key, Entry.Value);
			TArray<uint8> Inconsistent;
			if (!UGameplayStatics::SaveGameToMemory(Save, Inconsistent)) return false;
			const auto Untouched = Inconsistent;
			auto* OldArchive = UGameplayStatics::LoadGameFromMemory(Inconsistent);
			if (!OldArchive || !OldArchive->IsA(Type)) return false;
			const FQuestWorld Conflict;
			API::RestoreQuestState(Conflict.World, *Field->ContainerPtrToValuePtr<FSimpleQuestSaveSnapshot>(OldArchive));
			TestTrue(TEXT("Rejected archive intact"), Untouched == Inconsistent);
			FString Reason;
			TestFalse(TEXT("Three claims on two contributions are ambiguous"), API::IsQuestRestoreComplete(Conflict.World, Reason));
			TestTrue(TEXT("Conflict identifies placement and root"), Reason.Contains(TEXT("placement")) && Reason.Contains(TEXT("/Temp/")));
			TestTrue(TEXT("Cannot overwrite failed slot"), API::TryCaptureWithoutAdvancing(Conflict.World, Recaptured) != EQuestSnapshotCaptureResult::Captured);
		}
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestTriggerPlacementTest, "SimpleQuest.Runtime.Trigger.PlacementIdentity",
	QuestCompilePublicationTests::Flags)
bool FQuestTriggerPlacementTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	FPlacementGraphs Layout;
	if (!Layout.Build(false)) return false;
	auto& [Child,Left,Right] = Layout;
	const FQuestWorld Game;
	const auto Alias = StepTag(*Child.Graph, TEXT("First"));
	const auto Local = StepTag(*Left.Graph, TEXT("Placement.First"));
	auto Probe = [&](UQuestlineGraph* Graph)
	{
		return Cast<UQuestEditingObjectiveProbe>(USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(
			Game.World, StepTag(*Graph, TEXT("Placement.First"))));
	};
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Left.Graph);
	if (!TestNotNull(TEXT("The first placement is live"), Probe(Left.Graph))) return false;
	FGameplayTagContainer Watched;
	Watched.AddTag(Alias);
	Watched.AddTag(Local);
	auto* Trigger = SpawnTrigger(*Game.World, Watched);
	Trigger->SendTriggerEvent();
	TestEqual(TEXT("Two names of one step count once"), Probe(Left.Graph)->Triggers, 1);
	Trigger->RemoveTagsFromTrigger(FGameplayTagContainer(Local));
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Right.Graph);
	if (!TestNotNull(TEXT("The second placement is live"), Probe(Right.Graph))) return false;
	// A watched tag and the global class route must agree on the same two live placements.
	const auto CheckBoth = [&](const TCHAR* Route, auto&& Fire)
	{
		Probe(Left.Graph)->Triggers = Probe(Right.Graph)->Triggers = 0;
		Fire();
		for (auto* Graph : {Left.Graph, Right.Graph})
		{
			const auto* Recipient = Probe(Graph);
			TestEqual(FString::Printf(TEXT("%s reaches %s once"), Route, *Graph->GetPathName()),
				Recipient ? Recipient->Triggers : -1, 1);
		}
	};
	CheckBoth(TEXT("Shared name"), [&] { Trigger->SendTriggerEvent(); });
	CheckBoth(TEXT("Class filter"), [&]
	{
		Game.Instance->GetSubsystem<USignalSubsystem>()->PublishMessage(
			FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Channel.QuestTrigger")), FQuestTriggerFiredEvent(Trigger->GetOwner()));
	});
	// Start the standalone child before its name is also registered as an alias of both placements.
	// HQ-IDENTITY. Reset one contributor while its sibling still owns the same outcome.
	const auto Outcome = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	const auto Sibling = StepTag(*Right.Graph, TEXT("Placement.First"));
	auto HasPath = [&](FGameplayTag Tag) { return Game.Instance->GetSubsystem<UWorldStateSubsystem>()->HasFact(
		FQuestTagComposer::ResolvePathFactTag(Tag, Outcome.GetTagName())); };
	if (!CompleteInstance(Probe(Left.Graph), Outcome) || !CompleteInstance(Probe(Right.Graph), Outcome)) return false;
	if (!TestTrue(TEXT("Both placements contributed"), HasPath(Local) && HasPath(Sibling) && HasPath(Alias))) return false;
	USimpleQuestBlueprintLibrary::ActivateQuest(Game.World, Local);
	TestTrue(TEXT("Only the restarted placement drops its path"), !HasPath(Local) && HasPath(Sibling) && HasPath(Alias));

	USimpleQuestBlueprintLibrary::ResetQuestState(Game.World);
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Child.Graph);
	auto* Standalone = Cast<UQuestEditingObjectiveProbe>(USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(Game.World, Alias));
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Left.Graph);
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Right.Graph);
	if (!TestTrue(TEXT("The child is also running independently"), Standalone && Probe(Left.Graph) && Probe(Right.Graph)
		&& Standalone != Probe(Left.Graph)
		&& Standalone != Probe(Right.Graph))) return false;
	auto* LocalOnly = SpawnTrigger(*Game.World, FGameplayTagContainer(Local));
	Probe(Left.Graph)->Triggers = Probe(Right.Graph)->Triggers = Standalone->Triggers = 0;
	LocalOnly->SendTriggerEvent();
	TestEqual(TEXT("The requested placement alone is selected"), Probe(Left.Graph)->Triggers, 1);
	TestEqual(TEXT("A sibling is not selected by an alias used for notification"), Probe(Right.Graph)->Triggers, 0);
	TestEqual(TEXT("A notification alias cannot target a standalone graph"), Standalone->Triggers, 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestCompletionOwner, "SimpleQuest.Runtime.Trigger.RestartOnResolution", QuestCompilePublicationTests::Flags)
bool FQuestCompletionOwner::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	FCountingGraph Setup;
	if (!Setup.Build(UQuestEditingObjectiveProbe::StaticClass())) return false;
	auto& Graph = *Setup.Source.Graph;
	TArray<UQuestlineNode_Step*> Steps;
	Graph.QuestlineEdGraph->GetNodesOfClass(Steps);
	Steps[0]->TargetClasses.Add(TSoftClassPtr<AActor>(AActor::StaticClass()));
	FQuestlineGraphCompiler Compiler;
	if (!Compiler.Compile(&Graph)) return false;
	const FQuestWorld Game;
	auto* Old = Setup.Start(Game);
	auto* Signals = Game.Instance->GetSubsystem<USignalSubsystem>();
	TStrongObjectPtr<UQuestEditingStartObserver> Observer(NewObject<UQuestEditingStartObserver>());
	Observer->FirstStart = [&] { USimpleQuestBlueprintLibrary::ActivateQuest(Game.World, Setup.Tag); };
	Signals->SubscribeMessage(Setup.Tag, Observer.Get(), &UQuestEditingStartObserver::ObserveResolution, FSignalRoutingDefaults::ExactOnly);
	if (!CompleteInstance(Old, FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved")))) return false;
	auto* Next = Cast<UQuestEditingObjectiveProbe>(Setup.Get(Game));
	if (!TestTrue(TEXT("Callback restarted the same placement"), Next && Next != Old)) return false;
	Signals->PublishMessage(FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Channel.QuestTrigger")),
		FQuestTriggerFiredEvent(Game.World->SpawnActor<AActor>()));
	return TestEqual(TEXT("The replacement still receives the class event once"), Next->Triggers, 1);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestObserverRemovedDuringReplay, "SimpleCore.Signal.Observer.RemoveDuringRegistration", QuestCompilePublicationTests::Flags)
bool FQuestObserverRemovedDuringReplay::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	const FQuestWorld Game;
	auto* Facts = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
	auto* Component = NewObject<USimpleCoreObserverComponent>(Game.World->SpawnActor<AActor>());
	TStrongObjectPtr<UQuestEditingStartObserver> Watch(NewObject<UQuestEditingStartObserver>());
	const FGameplayTag A = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	const FGameplayTag B = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Channel.QuestTrigger"));
	for (auto Tag : { A, B }) { Facts->AddFact(Tag); Component->AddObservedFact(Tag, {}); }
	Watch->FirstStart = [&] { for (auto Tag : { A, B }) Component->RemoveObservedFact(Tag); };
	Component->OnFactAdded.AddDynamic(Watch.Get(), &UQuestEditingStartObserver::OnFactAdded);
	Component->RegisterFactObserver();
	TestTrue(TEXT("No authored records remain"), Component->GetObservedFacts().IsEmpty());
	TestEqual(TEXT("Only the first replay was requested"), Watch->AddedFacts.Num(), 1);
	for (auto Tag : { A, B }) { Facts->ClearFact(Tag); Facts->AddFact(Tag); }
	return TestEqual(TEXT("A removed observer stays removed"), Watch->AddedFacts.Num(), 1);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestCleanupOwnership, "SimpleQuest.Runtime.Trigger.CleanupOwnership", QuestCompilePublicationTests::Flags)
bool FQuestCleanupOwnership::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FCountingGraph Setup;
	const FGameplayTag Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	auto& Graph = *Setup.Source.Graph;
	SetReplay(Graph,true);
	auto* First = StartFirst(Graph);
	if (!First) return false;
	First->ObjectiveClass = UQuestEditingObjectiveProbe::StaticClass();
	AssignMissingPlacementIds(Graph);
	auto* Exit = AddNode<UQuestlineNode_Exit>(*Graph.QuestlineEdGraph);
	Exit->OutcomeTag = Solved;
	const FGuid Reward = AddXP(Graph,Solved,5);
	Graph.SetQuestlineID(UniqueName());
	FQuestlineGraphCompiler Compiler;
	if (!Wire(First,TEXT("Any Outcome"),Exit,TEXT("Outcome")) || !Compiler.Compile(&Graph)) return false;
	Setup.Tag = StepTag(Graph,TEXT("First"));
	enum class EChange { None, Reset, Load, Restart };
	for (const bool External : {false, true})
	for (const auto Change : {EChange::None, EChange::Reset, EChange::Load, EChange::Restart})
	{
		const FQuestWorld Game;
		auto* State = Game.Instance->GetSubsystem<UQuestStateSubsystem>();
		const auto Empty = API::CaptureQuestState(Game.World);
		TStrongObjectPtr<UQuestCompileRewardObserver> XP(NewObject<UQuestCompileRewardObserver>());
		ObserveXP(Game,*XP,Reward);
		auto* Old = Setup.Start(Game);
		if (!Old) return false;
		bool Entered = false;
		auto Handle = State->OnAnyRegistryChanged.AddLambda([&]
		{
			if (Entered) return;
			Entered = true;
			TestEqual(TEXT("Cleanup runs before publication"), State->GetResolutionCount(Setup.Tag), 0);
			if (Change == EChange::Reset) API::ResetQuestState(Game.World);
			if (Change == EChange::Load) API::RestoreQuestState(Game.World, Empty);
			if (Change == EChange::Restart)
			{
				API::EndQuestlineRun(Game.World, Setup.Source.Graph);
				Setup.Start(Game);
			}
		});
		if (External) API::ResolveQuest(Game.World, Setup.Tag, Solved);
		else CompleteInstance(Old, Solved);
		State->OnAnyRegistryChanged.Remove(Handle);
		TestTrue(TEXT("Intercepted cleanup"), Entered);
		const auto Done = FQuestTagComposer::ResolveStateFactTag(Setup.Tag,EQuestStateLeaf::Completed);
		TestEqual(TEXT("Only the uninterrupted step writes Completed"),Game.Instance->GetSubsystem<UWorldStateSubsystem>()->HasFact(Done), Change == EChange::None);
		TestEqual(TEXT("One graph exit reward, none on external resolution or interruption"), XP->Grants, Change == EChange::None && !External ? 1 : 0);
		TestEqual(TEXT("Only the uninterrupted operation may resolve"), State->GetResolutionCount(Setup.Tag), Change == EChange::None ? 1 : 0);
		if (Change == EChange::Restart)
		{
			auto* Replacement = Cast<UQuestEditingObjectiveProbe>(Setup.Get(Game));
			if (!TestTrue(TEXT("A new activation survives"), Replacement && Replacement != Old)) continue;
			SpawnTrigger(*Game.World, FGameplayTagContainer(Setup.Tag))->SendTriggerEvent();
			TestEqual(TEXT("New activation receives one event"), Replacement->Triggers, 1);
		}
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestFactReplay, "SimpleCore.Signal.Observer.ReRegister", QuestCompilePublicationTests::Flags)
bool FQuestFactReplay::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	const FGameplayTag A = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	const FGameplayTag B = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Channel.QuestTrigger"));
	for (const bool Reverse : {false, true})
	for (const bool Change : {false, true})
	{
		const FQuestWorld Game;
		auto* Facts = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
		auto* Component = NewObject<USimpleCoreObserverComponent>(Game.World->SpawnActor<AActor>());
		TStrongObjectPtr<UQuestEditingStartObserver> Watch(NewObject<UQuestEditingStartObserver>());
		for (auto Tag : { Reverse ? A : B, Reverse ? B : A }) { Facts->AddFact(Tag); Component->AddObservedFact(Tag, {}); }
		Component->RegisterFactObserver();
		Component->OnFactAdded.AddDynamic(Watch.Get(), &UQuestEditingStartObserver::OnFactAdded);
		Component->OnFactRemoved.AddDynamic(Watch.Get(), &UQuestEditingStartObserver::OnFactRemoved);
		if (Change) Watch->FirstStart = [&] { Facts->ClearFact(Watch->AddedFacts[0] == A ? B : A); };
		Component->RegisterFactObserver();
		TestEqual(TEXT("No stale replay"), Watch->AddedFacts.Num(), Change ? 1 : 2);
		TestEqual(TEXT("All keys listened before replay"), Watch->RemovedFacts.Num(), Change ? 1 : 0);
		for (auto Tag : {A,B}) Facts->ClearFact(Tag);
		TestEqual(TEXT("One loss per key"), Watch->RemovedFacts.Num(), 2);
		// T07. The public bus may retire the binding independently of the component.
		auto* Signals = Game.Instance->GetSubsystem<USignalSubsystem>();
		TestTrue(TEXT("Remove live observer through the channel"), Signals->UnsubscribeFromChannel(A, Component) > 0);
		Component->RegisterFactObserver();
		Watch->AddedFacts.Reset();
		Facts->AddFact(A);
		TestEqual(TEXT("Explicit registration restores exactly one live delivery"), Watch->AddedFacts.Num(), 1);
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestObservationReplay, "SimpleQuest.Observer.RemoveDuringRegistration", QuestCompilePublicationTests::Flags)
bool FQuestObservationReplay::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	FCountingGraph A, B;
	if (!A.Build() || !B.Build()) return false;
	FGameplayTagContainer Tags(A.Tag);
	Tags.AddTag(B.Tag);
	for (const bool Cancel : {false, true})
	{
		const FQuestWorld Game;
		if (!A.Start(Game) || !B.Start(Game)) return false;
		FQuestWatch Watch(Game, Tags, Cancel);
		TestEqual(TEXT("Initial subscriptions still requested"), Watch.Events->Starts, Cancel ? 1 : 2);
		USimpleQuestBlueprintLibrary::ResetQuestState(Game.World);
		if (!A.Start(Game) || !B.Start(Game)) return false;
		TestEqual(TEXT("Removal survives registration"), Watch.Events->Starts, Cancel ? 1 : 4);
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestObserverProjection, "SimpleQuest.Observer.RestoreProjection", QuestCompilePublicationTests::Flags)
bool FQuestObserverProjection::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FCountingGraph A,B,C;
	if (!A.Build() || !B.Build() || !C.Build()) return false;
	FGameplayTagContainer Tags(A.Tag);
	Tags.AddTag(B.Tag);
	Tags.AddTag(C.Tag);
	const FQuestWorld Source;
	const auto Empty = API::CaptureQuestState(Source.World);
	if (!C.Start(Source)) return false;
	const auto Other = API::CaptureQuestState(Source.World);
	for (const auto* Snapshot : {&Empty, &Other})
	{
		const FQuestWorld Game, Fresh;
		auto* State = Game.Instance->GetSubsystem<UQuestStateSubsystem>();
		FQuestWatch Watch(Game, Tags), Control(Fresh, Tags);
		if (!A.Start(Game) || !B.Start(Game)) return false;
		API::ActivateQuest(Game.World, A.Tag, {}, false);
		auto Invalid = *Snapshot;
		++Invalid.Version;
		TestFalse(TEXT("Unsupported version is refused"), API::TryApplyQuestSnapshot(Game.World, Invalid));
		TestTrue(TEXT("Old projection and refusal history intact"), Watch.Active().Num() == 2 && !State->GetRefusalHistory(A.Tag).IsEmpty());
		if (!RestoreChecked(*this, Game.World, *Snapshot) || !RestoreChecked(*this, Fresh.World, *Snapshot)) return false;
		const auto Expected = Snapshot == &Other ? FGameplayTagContainer(C.Tag) : FGameplayTagContainer();
		TestTrue(TEXT("Existing observer matches slot"), Watch.Active() == Expected);
		TestTrue(TEXT("Fresh observer matches slot"), Control.Active() == Expected);
		TestTrue(TEXT("Refusal history belongs to old session"), State->GetRefusalHistory(A.Tag).IsEmpty());
		TestEqual(TEXT("No synthetic start on restore"), Watch.Events->Starts, 2);
		TestEqual(TEXT("No replay to fresh observer"), Control.Events->Starts, 0);
		API::ResetQuestState(Game.World);
		TestTrue(TEXT("Reset removes all active tags"), Watch.Active().IsEmpty());
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestCaptureMutation, "SimpleQuest.Save.Schema.MutationDuringCapture", QuestCompilePublicationTests::Flags)
bool FQuestCaptureMutation::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	FCountingGraph Setup;
	if (!Setup.Build(UQuestEditingObjectiveProbe::StaticClass())) return false;
	const FQuestWorld Game;
	auto* Objective = Cast<UQuestEditingObjectiveProbe>(Setup.Start(Game));
	if (!Objective) return false;
	Objective->SetCurrentElements(1);
	auto* Facts = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
	const auto Fact = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	Objective->OnCapture = [=] { Facts->AddFact(Fact); };
	FSimpleQuestSaveSnapshot Data;
	auto Capture = [&] { return USimpleQuestBlueprintLibrary::TryCaptureWithoutAdvancing(Game.World, Data); };
	TestTrue(TEXT("A mutation invalidates the candidate"), Capture() != EQuestSnapshotCaptureResult::Captured);
	TestTrue(TEXT("Refused snapshot cannot be written"), Facts->HasFact(Fact) && Data.Version == FSimpleQuestSaveSnapshot::InvalidVersion);
	if (!TestTrue(TEXT("A retry captures the coherent state"), Capture() == EQuestSnapshotCaptureResult::Captured && Data.WorldFacts.Contains(Fact))) return false;
	// T09. Same live objective, same counters, different author policy.
	TestTrue(TEXT("Counters require progress by default"), Objective->GetProgressPolicy() == EQuestProgressPolicy::Required);
	Objective->SetPolicy(EQuestProgressPolicy::BlockCapture);
	TestTrue(TEXT("A blocked counter vetoes the whole snapshot"), Capture() != EQuestSnapshotCaptureResult::Captured
		&& Data.Version == FSimpleQuestSaveSnapshot::InvalidVersion);
	Objective->SetPolicy(EQuestProgressPolicy::Required);
	TestTrue(TEXT("Removing the veto re-enables capture"), Capture() == EQuestSnapshotCaptureResult::Captured);
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStepReactivationTest, "SimpleQuest.Runtime.Trigger.ReactivateOnFactRemoval",
	QuestCompilePublicationTests::Flags)
bool FQuestStepReactivationTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	FCountingGraph Setup;
	if (!Setup.Build(UQuestEditingObjectiveProbe::StaticClass(), false)) return false;
	auto& Source = Setup.Source;
	const FQuestWorld Game;
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Source.Graph);
	const auto Tag = StepTag(*Source.Graph, TEXT("First"));
	const auto Live = FQuestTagComposer::ResolveStateFactTag(Tag, EQuestStateLeaf::Live);
	auto* Before = USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(Game.World, Tag);
	TStrongObjectPtr<UQuestEditingStartObserver> Observer(NewObject<UQuestEditingStartObserver>());
	Observer->FirstStart = [&] { USimpleQuestBlueprintLibrary::ActivateQuest(Game.World, Tag); };
	Game.Instance->GetSubsystem<USignalSubsystem>()->SubscribeMessage(Live, Observer.Get(),
		&UQuestEditingStartObserver::ObserveFactRemoved, FSignalRoutingDefaults::ExactOnly);
	USimpleQuestBlueprintLibrary::DeactivateQuest(Game.World, Tag);
	auto* After = Cast<UQuestEditingObjectiveProbe>(USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(Game.World, Tag));
	if (!TestTrue(TEXT("The same step has a new activation"), Before && After && Before != After)) return false;
	const auto* State = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
	TestTrue(TEXT("The replacement stays live"), State->HasFact(Live));
	TestFalse(TEXT("The old activation cannot deactivate its replacement"),
		State->HasFact(FQuestTagComposer::ResolveStateFactTag(Tag, EQuestStateLeaf::Deactivated)));
	auto* Trigger = SpawnTrigger(*Game.World, FGameplayTagContainer(Tag));
	Trigger->SendTriggerEvent();
	TestEqual(TEXT("The replacement kept its trigger subscription"), After->Triggers, 1);
	Game.Instance->GetSubsystem<USignalSubsystem>()->PublishMessage(Tag, FQuestTriggerFiredEvent(Trigger->GetOwner()));
	TestEqual(TEXT("A single-channel fire reaches exactly one subscription"), After->Triggers, 2);
	const TStrongObjectPtr<UQuestEditingStartObserver> Watch(NewObject<UQuestEditingStartObserver>());
	Watch->FirstStart = [&] { Trigger->AddTagsToTrigger(FGameplayTagContainer(Tag)); };
	Trigger->OnQuestTriggerDeactivated.AddDynamic(Watch.Get(), &UQuestEditingStartObserver::OnTriggerRemoved);
	Trigger->RemoveTagsFromTrigger(FGameplayTagContainer(Tag));
	return TestTrue(TEXT("Re-watching in a callback keeps both the tag and its registration"),
		Trigger->GetRegisteredStepTagsToTrigger().HasTagExact(Tag)
		&& Game.Instance->GetSubsystem<UQuestStateSubsystem>()->GetActiveTriggersForTag(Tag).Num() == 1);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestReboundTrigger, "SimpleQuest.Runtime.Trigger.Rebound", QuestCompilePublicationTests::Flags)
bool FQuestReboundTrigger::RunTest(const FString&)
{
    using namespace QuestCompilePublicationTests;
    using API = USimpleQuestBlueprintLibrary;
    enum class ERoute { Raw, Component, Class };
    for (auto Route : {ERoute::Raw, ERoute::Component, ERoute::Class})
    for (bool Reset : {false, true})
    {
        FCountingGraph Setup;
        auto& Graph = *Setup.Source.Graph;
        SetReplay(Graph, true);
        if (!Setup.Build(UQuestEditingObjectiveProbe::StaticClass())) return false;
        const auto Channel = Route == ERoute::Class
            ? FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Channel.QuestTrigger")) : Setup.Tag;
        const auto Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
        auto& Root = *Graph.QuestlineEdGraph;
        TArray<UQuestlineNode_Step*> Steps;
        Root.GetNodesOfClass(Steps);
        if (Route == ERoute::Class) Steps[0]->TargetClasses.Add(TSoftClassPtr<AActor>(AActor::StaticClass()));
        auto* Exit = AddNode<UQuestlineNode_Exit>(Root);
        Exit->OutcomeTag = Solved;
        if (!Wire(Steps[0], TEXT("Any Outcome"), Exit, TEXT("Outcome"))) return false;
        const auto Reward = AddXP(Graph, Solved, 5);
        FQuestlineGraphCompiler Compiler;
        if (!Compiler.Compile(&Graph)) return false;
        const FQuestWorld Game;
        TStrongObjectPtr<UQuestCompileRewardObserver> Observer(NewObject<UQuestCompileRewardObserver>());
        ObserveXP(Game, *Observer, Reward);
        TStrongObjectPtr<UQuestEditingObjectiveProbe> Next;
        auto* Bus = Game.Instance->GetSubsystem<USignalSubsystem>();
        auto Listen = [&](TFunction<void()> Fn)
        {
            auto* Receiver = NewObject<UQuestExtensionListener>(Game.Instance.Get());
            Receiver->Callback = MoveTemp(Fn);
            FOnSignalReceived Delegate;
            Delegate.BindDynamic(Receiver, &UQuestExtensionListener::ReceiveDynamic);
            Bus->SubscribeMessageOfType(Channel, FQuestTriggerFiredEvent::StaticStruct(), Delegate, FSignalRoutingDefaults::ExactOnly);
            return TStrongObjectPtr<UQuestExtensionListener>(Receiver);
        };
        bool Restarted = false;
        auto First = Listen([&]
        {
            if (Restarted) return;
            Restarted = true;
            if (Reset) API::ResetQuestState(Game.World);
            else API::EndQuestlineRun(Game.World, &Graph);
            Next.Reset(Cast<UQuestEditingObjectiveProbe>(Setup.Start(Game)));
            if (!Next) return;
            Next->SetCurrentElements(2);
            Next->OnTriggered = [&] { CompleteInstance(Next.Get(), Solved); };
        });
        int32 Notices = 0;
        auto Witness = Listen([&] { ++Notices; });
        auto* Old = Setup.Start(Game);
        if (!TestNotNull(TEXT("Original recipient"), Old)) return false;
        FGameplayTagContainer Targets;
        Targets.AddTag(Setup.Tag);
        auto* Trigger = SpawnTrigger(*Game.World, Targets);
        auto Fire = [&]
        {
            if (Route == ERoute::Component) Trigger->SendTriggerEvent();
            else Bus->PublishMessage(Channel, FQuestTriggerFiredEvent(Trigger->GetOwner()));
        };
        AddInfo(FString::Printf(TEXT("route=%d reset=%d"), static_cast<int32>(Route), Reset));
        Fire();
        if (!TestTrue(TEXT("The first listener replaced the target"), Restarted && Next && Next.Get() != Old)) return false;
        TestEqual(TEXT("Only a change of generation cancels an ordinary notification"), Notices, Reset ? 0 : 1);
        TestEqual(TEXT("An old input cannot reach the new target"), Next->Triggers, 0);
        TestTrue(TEXT("The replacement is still waiting at 2/3"), Next.Get() == Setup.Get(Game) && Next->GetCurrentElements() == 2);
        auto* State = Game.Instance->GetSubsystem<UQuestStateSubsystem>();
        TestEqual(TEXT("No completion from a stale trigger"), State->GetResolutionCount(Graph.GetIdentityTag()), 0);
        TestEqual(TEXT("No reward from a stale trigger"), Observer->Grants, 0);
        Fire();
        TestEqual(TEXT("A new input reaches the replacement once"), Next->Triggers, 1);
        TestEqual(TEXT("The new action completes the graph"), State->GetResolutionCount(Graph.GetIdentityTag()), 1);
        TestEqual(TEXT("The new action grants the reward once"), Observer->Grants, 1);
        TestEqual(TEXT("Observers also receive the new input"), Notices, Reset ? 1 : 2);
    }
    return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestTriggerOwnsTargets, "SimpleQuest.Runtime.Trigger.OriginalRecipients",
	QuestCompilePublicationTests::Flags)
bool FQuestTriggerOwnsTargets::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	QuestTestFixtures::FCompileFixture First(*(TEXT("/Temp/") + UniqueName()));
	QuestTestFixtures::FCompileFixture Replaced(*(TEXT("/Temp/") + UniqueName()));
	QuestTestFixtures::FCompileFixture Last(*(TEXT("/Temp/") + UniqueName()));
	const FQuestWorld Game;
	FGameplayTagContainer Targets;
	for (auto* Fixture : {&First, &Replaced, &Last})
	{
		auto& Graph = *Fixture->Graph;
		Graph.SetQuestlineID(UniqueName());
		SetReplay(Graph, true);
		auto* Step = StartFirst(Graph);
		if (!Step) return false;
		Step->ObjectiveClass = UQuestEditingObjectiveProbe::StaticClass();
		FQuestlineGraphCompiler Compiler;
		if (!Compiler.Compile(&Graph)) return false;
		Targets.AddTag(StepTag(Graph, TEXT("First")));
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, &Graph);
	}
	auto Probe = [&](UQuestlineGraph* Graph)
	{
		return Cast<UQuestEditingObjectiveProbe>(USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(
			Game.World, StepTag(*Graph, TEXT("First"))));
	};
	auto* Trigger = SpawnTrigger(*Game.World, Targets);
	auto* Before = Probe(Replaced.Graph);
	if (!TestTrue(TEXT("All three recipients are live"), Probe(First.Graph) && Before && Probe(Last.Graph))) return false;
	Probe(First.Graph)->OnTriggered = [&]
	{
		USimpleQuestBlueprintLibrary::EndQuestlineRun(Game.World, Replaced.Graph);
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Replaced.Graph);
	};
	Trigger->SendTriggerEvent();
	auto* After = Probe(Replaced.Graph);
	if (!TestTrue(TEXT("The middle objective was replaced inside the first callback"), After && After != Before)) return false;
	TestEqual(TEXT("An independent listener still receives the action"), Probe(Last.Graph)->Triggers, 1);
	TestEqual(TEXT("A replacement waits for a fresh trigger"), After->Triggers, 0);
	Probe(First.Graph)->OnTriggered = nullptr;
	Trigger->SendTriggerEvent();
	return TestEqual(TEXT("The replacement receives the next action once"), After->Triggers, 1);
}

class FQuestGiveAllKeepsItsSession : public FAutomationTestBase
{
public:
	using FAutomationTestBase::FAutomationTestBase;
	bool RunVariant(const FString& Scenario);
};

bool FQuestGiveAllKeepsItsSession::RunVariant(const FString& Scenario)
{
	using namespace QuestCompilePublicationTests;
	const bool bReset = Scenario == TEXT("ResetAndRestart");
	const bool bRestartRoot = Scenario == TEXT("RestartOneRoot");
	const bool bSave = Scenario == TEXT("CaptureAndSave");
	const bool bNested = Scenario == TEXT("CaptureDuringNestedDispatch");
	const auto Fixture = MakeShared<QuestTestFixtures::FCompileFixture>(*(TEXT("/Temp/") + UniqueName()));
	auto& Main = *Fixture;
	QuestTestFixtures::FCompileFixture Other(*(TEXT("/Temp/") + UniqueName()));
	Main.Graph->SetQuestlineID(UniqueName());
	TArray<UQuestlineNode_Step*> Steps;
	Main.Graph->QuestlineEdGraph->GetNodesOfClass(Steps);
	AssignMissingPlacementIds(*Main.Graph);
	if (Steps.Num() != 2 || !StartFirst(*Main.Graph)
		|| !Wire(EntryOf(*Main.Graph->QuestlineEdGraph), TEXT("Entered"), Steps[1], TEXT("Activate"))) return false;
	const bool bEnabled = Scenario == TEXT("RestoreEnabledOffer");
	const bool bRestoreOffer = bEnabled || Scenario == TEXT("RestoreBlockedOffer");
	const auto Required = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	if (bRestoreOffer)
	{
		auto* Condition = AddNode<UQuestlineNode_PrerequisiteFactTag>(*Main.Graph->QuestlineEdGraph);
		Condition->FactTag = Required;
		if (!Wire(Condition, TEXT("Exit"), Steps[1], TEXT("Prerequisites"))) return false;
	}
	SetReplay(*Main.Graph, true);
	FQuestlineGraphCompiler Compiler;
	if (!Compiler.Compile(Main.Graph)) return false;
	const FGameplayTag First = StepTag(*Main.Graph, TEXT("First"));
	const FGameplayTag Second = StepTag(*Main.Graph, TEXT("Second"));
	FGameplayTag Independent;
	if (bRestartRoot)
	{
		AssignMissingPlacementIds(*Other.Graph);
	Other.Graph->SetQuestlineID(UniqueName());
		if (!StartFirst(*Other.Graph) || !Compiler.Compile(Other.Graph)) return false;
		Independent = StepTag(*Other.Graph, TEXT("First"));
	}

	const auto SourceGame = MakeShared<FQuestWorld>();
	const FQuestWorld& Game = *SourceGame;
	FGameplayTagContainer Offered;
	Offered.AddTag(First);
	Offered.AddTag(Second);
	if (bRestartRoot) Offered.AddTag(Independent);
	const auto SpawnGiver = [&](const FQuestWorld& Target) -> UQuestGiverComponent*
	{
		AActor* NPC = Target.World ? Target.World->SpawnActor<AActor>() : nullptr;
		if (!NPC) return nullptr;
		auto* Component = NewObject<UQuestGiverComponent>(NPC);
		Component->AddTagsToGive(Offered);
		NPC->AddInstanceComponent(Component);
		Component->RegisterComponent();
		if (!Component->HasBeenInitialized()) static_cast<UActorComponent*>(Component)->InitializeComponent();
		if (!NPC->HasActorBegunPlay()) NPC->DispatchBeginPlay();
		Target.World->GetTimerManager().Tick(0.01f);
		return Component;
	};
	auto* Giver = SpawnGiver(Game);
	if (!TestNotNull(TEXT("An NPC exists in the quest world"), Giver)) return false;
	auto* Owner = Giver->GetOwner();
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Main.Graph);
	if (bRestartRoot) USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Other.Graph);
	if (bRestoreOffer)
	{
		FSimpleQuestSaveSnapshot Saved;
		if (!TestFalse(TEXT("The offer starts disabled"), Giver->GetEnabledQuests().HasTagExact(Second)) ||
			!TestEqual(TEXT("Pending offers support strict save"), USimpleQuestBlueprintLibrary::TryCaptureWithoutAdvancing(Game.World, Saved),
				EQuestSnapshotCaptureResult::Captured)) return false;
		if (bEnabled)
		{
			using API = USimpleQuestBlueprintLibrary;
			for (bool Direct : {false,true})
			for (int Registration : {0,1,2})
			{
				TUniquePtr<FQuestWorld> Fresh;
				if (Registration) Fresh = MakeUnique<FQuestWorld>();
				const FQuestWorld& Target = Fresh ? *Fresh : Game;
				auto* NPC = Registration == 0 ? Giver : Registration == 1 ? SpawnGiver(Target) : nullptr;
				if (!Registration && Giver->GetEnabledQuests().HasTagExact(First)) Giver->GiveAllQuests();
				TStrongObjectPtr<UQuestEditingStartObserver> Events(NewObject<UQuestEditingStartObserver>());
				if (NPC)
				{
					NPC->OnGiveAvailabilityChanged.AddDynamic(Events.Get(), &UQuestEditingStartObserver::OnOffersChanged);
					Events->OnAvailability = [&]
					{
						FString Reason;
						TestFalse(TEXT("No readiness during offer publication"), API::IsQuestRestoreComplete(Target.World, Reason));
					};
				}
				if (!RestoreChecked(*this, Target.World, Saved)) return false;
				if (!NPC) NPC = SpawnGiver(Target);
				if (!NPC) return false;
				if (Registration != 2)
				{
					NPC->OnGiveAvailabilityChanged.RemoveDynamic(Events.Get(), &UQuestEditingStartObserver::OnOffersChanged);
					TestEqual(TEXT("One change to the available set"), Events->OffersChanged, 1);
				}
				TestTrue(TEXT("First offer restored"), NPC->GetEnabledQuests().HasTagExact(First));
				TestTrue(TEXT("No old grants"), NPC->GetGivenQuests().IsEmpty());
				TestFalse(TEXT("No grant on load"), API::GetActiveObjectiveForTag(Target.World, First) != nullptr);
				if (Direct) NPC->GiveQuest(First); else NPC->GiveAllQuests();
				TestTrue(TEXT("Only the available quest was given"), NPC->GetGivenQuests() == FGameplayTagContainer(First));
				TestFalse(TEXT("Second remains blocked"), NPC->GetEnabledQuests().HasTagExact(Second));
				TestNotNull(TEXT("First actually started"), API::GetActiveObjectiveForTag(Target.World, First));
				const auto* State = Target.Instance->GetSubsystem<UQuestStateSubsystem>();
				TestEqual(TEXT("Exactly one activation"), State->GetEntryHistory(First).Num(), 1);
				TestTrue(TEXT("No blocked activation"), State->GetEntryHistory(Second).IsEmpty());
			}
			return !HasAnyErrors();
		}
		const FQuestWorld Next;
		auto* Restored = SpawnGiver(Next);
		if (!Restored) return false;
		USimpleQuestBlueprintLibrary::RestoreQuestState(Next.World, Saved);
		FString Why;
		if (!TestTrue(TEXT("Restored pending offers are ready"), USimpleQuestBlueprintLibrary::IsQuestRestoreComplete(Next.World, Why))) return false;
		TestFalse(TEXT("The second offer still waits"), Restored->GetEnabledQuests().HasTagExact(Second));
		auto* Facts = Next.Instance->GetSubsystem<UWorldStateSubsystem>();
		Facts->AddFact(Required);
		TestTrue(TEXT("The first matching fact unlocks the restored offer"), Restored->GetEnabledQuests().HasTagExact(Second));
		// A status callback can tear down the very watch being reevaluated.
		auto* Registry = Next.Instance->GetSubsystem<UQuestStateSubsystem>();
		bool Cancelled = false;
		const auto Handle = Registry->OnAnyRegistryChanged.AddLambda([&]
		{
			if (Cancelled || Registry->GetQuestPrereqStatus(Second).bSatisfied) return;
			Cancelled = true;
			USimpleQuestBlueprintLibrary::DeactivateQuest(Next.World, Second);
		});
		Facts->RemoveFact(Required);
		Registry->OnAnyRegistryChanged.Remove(Handle);
		Facts->AddFact(Required);
		return TestTrue(TEXT("A removed offer cannot be revived by an old watch"), Cancelled && !Restored->GetEnabledQuests().HasTagExact(Second));
	}
	for (FGameplayTag Tag : Offered)
	{
		if (!TestTrue(TEXT("The registered NPC offers every quest before interaction"), Giver->GetEnabledQuests().HasTagExact(Tag))) return false;
	}

	const TStrongObjectPtr<UQuestEditingStartObserver> Observer(NewObject<UQuestEditingStartObserver>());
	if (Scenario == TEXT("Reoffer"))
	{
		Giver->OnGiveAvailabilityChanged.AddDynamic(Observer.Get(), &UQuestEditingStartObserver::OnOffersChanged);
		Observer->OnAvailability = [Giver, Offered] { Giver->AddTagsToGive(Offered); };
		Giver->SetQuestTagsToGive({});
		Giver->OnGiveAvailabilityChanged.RemoveDynamic(Observer.Get(), &UQuestEditingStartObserver::OnOffersChanged);
		TestEqual(TEXT("The reoffered quest retains its registered NPC"),
			USimpleQuestBlueprintLibrary::GetActiveGiversForTag(Game.World, First).Num(), 1);
	}
	Giver->OnQuestGiven.AddDynamic(Observer.Get(), &UQuestEditingStartObserver::OnQuestGiven);
	ON_SCOPE_EXIT { Giver->OnQuestGiven.RemoveDynamic(Observer.Get(), &UQuestEditingStartObserver::OnQuestGiven); };
	Observer->FirstStart = [&]
	{
		if (bReset) USimpleQuestBlueprintLibrary::ResetQuestState(Game.World);
		else if (bRestartRoot) USimpleQuestBlueprintLibrary::EndQuestlineRun(Game.World, Main.Graph);
		if (bReset || bRestartRoot) USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Main.Graph);
	};

	auto* Signals = Game.Instance->GetSubsystem<USignalSubsystem>();
	const FGameplayTag GiveChannel = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Channel.Given"));
	FDelegateHandle Listener;
	ON_SCOPE_EXIT { if (Listener.IsValid()) Signals->UnsubscribeMessage(GiveChannel, Listener); };
	const FString Slot = UniqueName();
	UObject* Save = nullptr;
	UFunction* RequestSave = nullptr;
	if (bSave)
	{
		auto* SaveClass = FindObject<UClass>(nullptr, TEXT("/Script/SimpleQuest.QuickStartSaveSubsystem"));
		Save = SaveClass ? Game.Instance->GetSubsystemBase(SaveClass) : nullptr;
		RequestSave = Save ? Save->FindFunction(TEXT("RequestSave")) : nullptr;
		if (!TestNotNull(TEXT("The game has a real QuickStart save entry point"), RequestSave)) return false;
	}
	int32 OfferedRequests = 0;
	if (bSave || bNested)
	{
		const auto CheckBusy = [&]
		{
			FSimpleQuestSaveSnapshot Partial;
			TestEqual(TEXT("A listener after the manager cannot capture an in-flight GiveAll"),
				USimpleQuestBlueprintLibrary::TryCaptureQuestState(Game.World, Partial), EQuestSnapshotCaptureResult::Busy);
			TestEqual(TEXT("A busy snapshot is invalid for saving"), Partial.Version, FSimpleQuestSaveSnapshot::InvalidVersion);
		};
		Observer->OnGiveRequest = [&, CheckBusy](const FQuestGivenEvent& Event)
		{
			++OfferedRequests;
			CheckBusy();
			if (Event.GetQuestTag() != First) return;
			TestTrue(TEXT("This observer sees the first grant with the second still pending"), Game.IsActive(*Main.Graph, TEXT("First"))
				&& Giver->GetEnabledQuests().HasTagExact(Second));
			if (bNested)
			{
				Giver->GiveAllQuests();
				CheckBusy();
				return;
			}
			FStructOnScope Arguments(RequestSave);
			auto* SlotName = FindFProperty<FStrProperty>(RequestSave, TEXT("SlotName"));
			if (!TestNotNull(TEXT("The QuickStart action accepts a slot"), SlotName)) return;
			*SlotName->ContainerPtrToValuePtr<FString>(Arguments.GetStructMemory()) = Slot;
			Save->ProcessEvent(RequestSave, Arguments.GetStructMemory());
			TestFalse(TEXT("The save cannot be written between the accepted requests"), (UGameplayStatics::DoesSaveGameExist(Slot, 0) || UGameplayStatics::DoesSaveGameExist(Slot + TEXT(".v2"), 0)));
		};
		Listener = Signals->SubscribeMessage(GiveChannel, Observer.Get(), &UQuestEditingStartObserver::ObserveGiveRequest,
			FSignalRoutingDefaults::ExactOnly);
	}
	Giver->GiveAllQuests();
	if (bSave || bNested) TestEqual(TEXT("The public request listener saw both grants"), OfferedRequests, 2);
	TArray<FGameplayTag> ExpectedGives{First};
	if (bRestartRoot) ExpectedGives.Add(Independent);
	else if (!bReset) ExpectedGives.Add(Second);
	TArray<FGameplayTag> Given;
	for (const auto& [Tag, Instigator] : Observer->QuestGives)
	{
		Given.Add(Tag);
		TestTrue(TEXT("The public callback still knows which NPC gave each quest"), Instigator.Get() == Owner);
	}
	TestTrue(TEXT("The NPC delivers the accepted quests once in authored order"), Given == ExpectedGives);

	FSimpleQuestSaveSnapshot Snapshot;
	if (!TestEqual(TEXT("Capture is available after the interaction returns"),
		USimpleQuestBlueprintLibrary::TryCaptureQuestState(Game.World, Snapshot), EQuestSnapshotCaptureResult::Captured)) return false;
	const auto* State = Game.Instance->GetSubsystem<UQuestStateSubsystem>();
	for (FGameplayTag Tag : Offered)
	{
		if (bRestartRoot && Tag == First) continue;
		const bool bLive = !bReset && (Tag == Independent || !bRestartRoot);
		const UQuestObjective* Objective = USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(Game.World, Tag);
		TestEqual(TEXT("Only an accepted current quest owns the exact objective"), Objective && Objective->GetOwningStepTag() == Tag, bLive);
		TestEqual(TEXT("A stale give does not record an Entry in the replacement run"), State->GetEntryCount(Tag), bLive ? 1 : 0);
		TestEqual(TEXT("The NPC still offers a quest which the old interaction did not consume"),
			Giver->GetEnabledQuests().HasTagExact(Tag), !bLive);
		for (const EQuestStateLeaf Leaf : {EQuestStateLeaf::PendingGiver, EQuestStateLeaf::Live, EQuestStateLeaf::Started})
		{
			const FGameplayTag Fact = FQuestTagComposer::ResolveStateFactTag(Tag, Leaf);
			const bool bExpectedFact = Leaf == EQuestStateLeaf::PendingGiver ? !bLive : bLive;
			TestEqual(TEXT("Captured state reflects just the accepted interaction"), Snapshot.WorldFacts.FindRef(Fact), bExpectedFact ? 1 : 0);
		}
	}
	if (bSave && !HasAnyErrors())
	{
		ADD_LATENT_AUTOMATION_COMMAND(FDelayedFunctionLatentCommand([this, SourceGame, Fixture, Slot, First, Second]
		{
			SourceGame->Instance->GetTimerManager().Tick(0.016f);
			const FString Versioned = Slot + TEXT(".v2");
			ON_SCOPE_EXIT { UGameplayStatics::DeleteGameInSlot(Versioned, 0); };
			TestFalse(TEXT("Old slot untouched"), UGameplayStatics::DoesSaveGameExist(Slot, 0));
			auto* SaveGame = UGameplayStatics::LoadGameFromSlot(Versioned, 0);
			const auto* Saved = SaveGame ? FindFProperty<FStructProperty>(SaveGame->GetClass(), TEXT("Snapshot")) : nullptr;
			if (!TestTrue(TEXT("A later tick writes a complete QuickStart save"), Saved && Saved->Struct == FSimpleQuestSaveSnapshot::StaticStruct())) return;
			const auto& SavedSnapshot = *Saved->ContainerPtrToValuePtr<FSimpleQuestSaveSnapshot>(SaveGame);
			if (!TestTrue(TEXT("The saved slot identifies the granted questline"), SavedSnapshot.ActiveGraphs.Contains(FSoftObjectPath(Fixture->Graph)))) return;
			const FQuestWorld Restored;
			if (!TestNotNull(TEXT("A fresh world can consume the save"), Restored.World)) return;
			if (!TestTrue(TEXT("The actual saved snapshot can be applied"),
				USimpleQuestBlueprintLibrary::TryApplyQuestSnapshot(Restored.World, SavedSnapshot))) return;
			USimpleQuestBlueprintLibrary::RestoreQuestGraphs(Restored.World);
			for (FGameplayTag Tag : {First, Second})
			{
				const auto* Objective = USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(Restored.World, Tag);
				TestTrue(TEXT("Both granted objectives are restored on their original steps"), Objective && Objective->GetOwningStepTag() == Tag);
			}
		}, 0.3f));
	}
	return !HasAnyErrors();
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestGiveAllKeepsItsSession_AuthoredOrder, FQuestGiveAllKeepsItsSession, "SimpleQuest.Runtime.GiveAllKeepsItsSession.AuthoredOrder", QuestCompilePublicationTests::Flags)
bool FQuestGiveAllKeepsItsSession_AuthoredOrder::RunTest(const FString&)
{
	return RunVariant(TEXT("AuthoredOrder"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestGiveAllKeepsItsSession_CaptureAndSave, FQuestGiveAllKeepsItsSession, "SimpleQuest.Runtime.GiveAllKeepsItsSession.CaptureAndSave", QuestCompilePublicationTests::Flags)
bool FQuestGiveAllKeepsItsSession_CaptureAndSave::RunTest(const FString&)
{
	return RunVariant(TEXT("CaptureAndSave"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestGiveAllKeepsItsSession_CaptureDuringNestedDispatch, FQuestGiveAllKeepsItsSession, "SimpleQuest.Runtime.GiveAllKeepsItsSession.CaptureDuringNestedDispatch", QuestCompilePublicationTests::Flags)
bool FQuestGiveAllKeepsItsSession_CaptureDuringNestedDispatch::RunTest(const FString&)
{
	return RunVariant(TEXT("CaptureDuringNestedDispatch"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestGiveAllKeepsItsSession_Reoffer, FQuestGiveAllKeepsItsSession, "SimpleQuest.Runtime.GiveAllKeepsItsSession.Reoffer", QuestCompilePublicationTests::Flags)
bool FQuestGiveAllKeepsItsSession_Reoffer::RunTest(const FString&)
{
	return RunVariant(TEXT("Reoffer"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestGiveAllKeepsItsSession_ResetAndRestart, FQuestGiveAllKeepsItsSession, "SimpleQuest.Runtime.GiveAllKeepsItsSession.ResetAndRestart", QuestCompilePublicationTests::Flags)
bool FQuestGiveAllKeepsItsSession_ResetAndRestart::RunTest(const FString&)
{
	return RunVariant(TEXT("ResetAndRestart"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestGiveAllKeepsItsSession_RestartOneRoot, FQuestGiveAllKeepsItsSession, "SimpleQuest.Runtime.GiveAllKeepsItsSession.RestartOneRoot", QuestCompilePublicationTests::Flags)
bool FQuestGiveAllKeepsItsSession_RestartOneRoot::RunTest(const FString&)
{
	return RunVariant(TEXT("RestartOneRoot"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestGiveAllKeepsItsSession_RestoreBlockedOffer, FQuestGiveAllKeepsItsSession, "SimpleQuest.Runtime.GiveAllKeepsItsSession.RestoreBlockedOffer", QuestCompilePublicationTests::Flags)
bool FQuestGiveAllKeepsItsSession_RestoreBlockedOffer::RunTest(const FString&)
{
	return RunVariant(TEXT("RestoreBlockedOffer"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestGiveAllKeepsItsSession_RestoreEnabledOffer, FQuestGiveAllKeepsItsSession, "SimpleQuest.Runtime.GiveAllKeepsItsSession.RestoreEnabledOffer", QuestCompilePublicationTests::Flags)
bool FQuestGiveAllKeepsItsSession_RestoreEnabledOffer::RunTest(const FString&)
{
	return RunVariant(TEXT("RestoreEnabledOffer"));
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestRegistryDiagnostic, "SimpleQuest.Save.RegistryReentryDiagnostic", QuestCompilePublicationTests::Flags)
bool FQuestRegistryDiagnostic::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FCountingGraph Graph;
	const FQuestWorld Origin;
	if (!Graph.Build() || !Graph.Start(Origin)) return false;
	Graph.Get(Origin)->SetCurrentElements(2);
	FSimpleQuestSaveSnapshot Saved;
	if (API::TryCaptureWithoutAdvancing(Origin.World, Saved) != EQuestSnapshotCaptureResult::Captured) return false;
	for (bool Delayed : {false, true})
	for (bool Manual : {false, true})
	{
		const FQuestWorld Target;
		auto* State = Target.Instance->GetSubsystem<UQuestStateSubsystem>();
		TFunction<void()> Reply;
		if (Delayed)
		{
			Target.Instance->GetSubsystem<UQuestManagerSubsystem>()->HoldLoadResponse =
				[&Reply](TFunction<void()> Deliver) { Reply = MoveTemp(Deliver); };
		}
		bool Sent = false, Early = false;
		const auto Subscription = State->OnAnyRegistryChanged.AddLambda([&]
		{
			if (Sent) return;
			Sent = true;
			FString Reason;
			Early = API::IsQuestRestoreComplete(Target.World, Reason);
			if (Manual) API::RestoreQuestline(Target.World, Graph.Source.Graph);
		});
		API::TryApplyQuestSnapshot(Target.World, Saved, false);
		State->OnAnyRegistryChanged.Remove(Subscription);
		API::RestoreQuestGraphs(Target.World);
		if (Delayed)
		{
			if (!TestTrue(TEXT("The actual loader supplied its answer"), !!Reply)) return false;
			Reply();
		}
		FSimpleQuestSaveSnapshot Next;
		const auto Status = API::TryCaptureWithoutAdvancing(Target.World, Next);
		int32 Progress = Graph.Get(Target) ? Graph.Get(Target)->GetCurrentElements() : -1;
		AddInfo(FString::Printf(TEXT("D01 delayed=%d manual=%d notified=%d early=%d progress=%d capture=%d placements=%d"),
			Delayed, Manual, Sent, Early, Progress, Status == EQuestSnapshotCaptureResult::Captured, Next.RequiredPlacements.Num()));
		if (!Manual) TestTrue(TEXT("Standard restore keeps 2/3 and capture"), Sent && !Early && Progress == 2 &&
			Status == EQuestSnapshotCaptureResult::Captured && Next.RequiredPlacements.Num() == 1);
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestSlotOwner, "SimpleQuest.Save.QuickStartSlotOwners", QuestCompilePublicationTests::Flags)
bool FQuestSlotOwner::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	const FQuestWorld Game;
	auto* Type = FindObject<UClass>(nullptr, TEXT("/Script/SimpleQuest.QuickStartSaveGame"));
	auto* Service = Game.Instance->GetSubsystemBase(FindObjectChecked<UClass>(nullptr, TEXT("/Script/SimpleQuest.QuickStartSaveSubsystem")));
	const auto* Field = FindFProperty<FStructProperty>(Type, TEXT("Snapshot"));
	if (!Service || !Field) return false;
	const auto Command = [&](FName Name, const FString& Slot)
	{
		auto* Func = Service->FindFunctionChecked(Name);
		FStructOnScope Params(Func);
		*FindFProperty<FStrProperty>(Func, TEXT("SlotName"))->ContainerPtrToValuePtr<FString>(Params.GetStructMemory()) = Slot;
		Service->ProcessEvent(Func, Params.GetStructMemory());
		auto* Result = CastField<FBoolProperty>(Func->GetReturnProperty());
		return Result && Result->GetPropertyValue_InContainer(Params.GetStructMemory());
	};
	const auto Bytes = [](const FString& Slot)
	{
		TArray<uint8> Image;
		UGameplayStatics::LoadDataFromSlot(Image, Slot, 0);
		return Image;
	};
	auto* State = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
	const auto Fact = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	for (bool Reverse : {false,true})
	{
		const FString A = UniqueName(), B = A + TEXT(".v2"), C = B + TEXT(".v2");
		ON_SCOPE_EXIT { for (const auto& Path : {A,B,C}) if (UGameplayStatics::DoesSaveGameExist(Path,0)) UGameplayStatics::DeleteGameInSlot(Path,0); };
		const auto Store = [&](const FString& Name, int32 Value)
		{
			State->RestoreFacts({{Fact,Value}});
			Command(TEXT("RequestSave"), Name);
			TestTrue(TEXT("Owner sees own slot"), Command(TEXT("HasSave"), Name));
		};
		Store(Reverse ? B : A, Reverse ? 20 : 10);
		TestFalse(TEXT("A single file has only one logical name"), Command(TEXT("HasSave"), Reverse ? A : B));
		const auto First = Bytes(Reverse ? C : B);
		Store(Reverse ? A : B, Reverse ? 10 : 20);
		TestTrue(TEXT("Neighbor bytes unchanged"), First.Num() && Bytes(Reverse ? C : B) == First);
		for (const auto& Name : {A,B})
		{
			State->RestoreFacts({});
			Command(TEXT("RequestLoad"), Name);
			TestEqual(TEXT("Load selects the logical owner"), State->GetFactValue(Fact), Name == A ? 10 : 20);
			USimpleQuestBlueprintLibrary::ResetQuestState(Game.World);
		}
	}
	for (int32 Schema : {1,2,3,99,0,-1,-2,-3,-4})
	{
		const FString A = UniqueName(), B = A + TEXT(".v2");
		ON_SCOPE_EXIT { if (UGameplayStatics::DoesSaveGameExist(B,0)) UGameplayStatics::DeleteGameInSlot(B,0); };
		TArray<uint8> Image;
		if (Schema == 0)
		{
			if (!FFileHelper::LoadFileToArray(Image, *(FPaths::ProjectDir() / TEXT("Scripts/Fixtures/HardQuest-v1.sav")))) return false;
		}
		else if (Schema == -4)
		{
			if (!FFileHelper::LoadFileToArray(Image, *(FPaths::ProjectDir() / TEXT("Scripts/Fixtures/HardQuest-v2.sav")))) return false;
		}
		else if (Schema == -1) Image = {0,0,0,0};
		else
		{
			auto* File = UGameplayStatics::CreateSaveGameObject(Type);
			auto& Snapshot = *Field->ContainerPtrToValuePtr<FSimpleQuestSaveSnapshot>(File);
			Snapshot.Version = Schema < 0 ? FSimpleQuestSaveSnapshot::CurrentVersion : Schema;
			if (Schema == -2)
				if (auto* Owner = FindFProperty<FStrProperty>(Type, TEXT("LogicalSlot")))
					*Owner->ContainerPtrToValuePtr<FString>(File) = TEXT("another owner");
			if (!UGameplayStatics::SaveGameToMemory(File, Image)) return false;
			if (Schema == -3) Image.Pop(); // Retain the header and schema, truncate the payload.
		}
		if (!UGameplayStatics::SaveDataToSlot(Image,B,0)) return false;
		TestEqual(TEXT("Owner under suffix convention"), Command(TEXT("HasSave"), A), Schema == 2 || Schema == 3 || Schema == -4);
		TestEqual(TEXT("Owner under literal convention"), Command(TEXT("HasSave"), B), Schema == 1 || Schema == 0);
		if (Schema == 3) continue;
		for (int32 Attempt = 0; Attempt < 2; ++Attempt)
		{
			Command(TEXT("RequestSave"), A);
			TestTrue(TEXT("A refused write preserves every byte"), Image == Bytes(B));
		}
	}
    // Use the same optional Write/Read pair as Schema.Continuation. Without a token
    // the test runs in one process and removes only its own fresh slots.
    using API = USimpleQuestBlueprintLibrary;
    FString Arg, Mode, Token;
    FGuid Key = FGuid::NewGuid();
    if (FParse::Value(FCommandLine::Get(), TEXT("QuestProbe="), Arg) &&
        (!Arg.Split(TEXT(":"), &Mode, &Token) || (Mode != TEXT("Write") && Mode != TEXT("Read"))
            || !FGuid::ParseExact(Token, EGuidFormats::Digits, Key))) return false;
    const FString Prefix = TEXT("QuestRefusal_") + Key.ToString(EGuidFormats::Digits);
    const FString A = Prefix + TEXT("_A"), B = Prefix + TEXT("_B"), C = Prefix + TEXT("_C");
    const FString FileA = A + TEXT(".v2"), FileB = B + TEXT(".v2");
    const TArray<FString> EmptyPaths{A, B, C, C + TEXT(".v2"), FileA + TEXT(".v2"), FileB + TEXT(".v2")};
    auto CheckPaths = [&]
    {
        for (const auto& Path : EmptyPaths)
            if (!TestFalse(*Path, UGameplayStatics::DoesSaveGameExist(Path, 0))) return false;
        return true;
    };
    FCountingGraph Graph(Key);
    if (!CheckPaths() || !Graph.Build()) return false;
    if (Mode != TEXT("Read"))
    {
        if (UGameplayStatics::DoesSaveGameExist(FileA, 0) || UGameplayStatics::DoesSaveGameExist(FileB, 0)) return false;
        ON_SCOPE_EXIT
        {
            if (Mode.IsEmpty())
                for (const auto& Path : {FileA, FileB})
                    if (UGameplayStatics::DoesSaveGameExist(Path, 0)) UGameplayStatics::DeleteGameInSlot(Path, 0);
        };
        auto* Live = Graph.Start(Game);
        if (!Live) return false;
        Live->SetCurrentElements(2);
        FSimpleQuestSaveSnapshot Snapshot;
        const TArray<uint8> Unreadable{0, 0, 0, 0};
        if (!UGameplayStatics::SaveDataToSlot(Unreadable, FileB, 0)) return false;
        AddExpectedMessagePlain(TEXT("RequestLoad: no save in slot"), EAutomationExpectedMessageFlags::Contains, 1);
        Command(TEXT("RequestLoad"), B);
        TestTrue(TEXT("An unreadable file remains intact"), Bytes(FileB) == Unreadable);
        TestEqual(TEXT("An adapter refusal never reaches the manager"), API::TryCaptureWithoutAdvancing(Game.World, Snapshot),
            EQuestSnapshotCaptureResult::Captured);
        Command(TEXT("RequestSave"), A);
        const auto Good = Bytes(FileA);
        auto* File = UGameplayStatics::CreateSaveGameObject(Type);
        if (!File || Good.IsEmpty() || Snapshot.ObjectiveStates.IsEmpty()) return false;
        for (auto& Pair : Snapshot.ObjectiveStates) Pair.Value.bHasState = false;
        *Field->ContainerPtrToValuePtr<FSimpleQuestSaveSnapshot>(File) = Snapshot;
        auto* Owner = FindFProperty<FStrProperty>(Type, TEXT("LogicalSlot"));
        if (!Owner) return false;
        *Owner->ContainerPtrToValuePtr<FString>(File) = B;
        if (!UGameplayStatics::SaveGameToSlot(File, FileB, 0)) return false;
        const auto Rejected = Bytes(FileB);
        if (Rejected.IsEmpty() || !Command(TEXT("HasSave"), B)) return false;
        int32 Attempt = 0;
        auto Verify = [&]
        {
            const auto CurrentA = Bytes(FileA), CurrentB = Bytes(FileB);
            if (!CheckPaths() || !TestTrue(TEXT("Both physical images unchanged"), CurrentA == Good && CurrentB == Rejected)) return false;
            if (Mode == TEXT("Write"))
            {
                const auto Stem = FPaths::ProjectSavedDir() / TEXT("Automation") / (Prefix + FString::FromInt(Attempt++));
                if (!FFileHelper::SaveArrayToFile(CurrentA, *(Stem + TEXT("_A.bin")), &IFileManager::Get(), FILEWRITE_NoReplaceExisting)
                    || !FFileHelper::SaveArrayToFile(CurrentB, *(Stem + TEXT("_B.bin")), &IFileManager::Get(), FILEWRITE_NoReplaceExisting)) return false;
            }
            return true;
        };
        if (!Verify()) return false;
        AddExpectedMessagePlain(TEXT("Quest snapshot rejected: Missing objective state marker"), EAutomationExpectedMessageFlags::Contains, 1);
        Command(TEXT("RequestLoad"), B);
        if (!TestTrue(TEXT("Manager refused B before replacing A"), Graph.Get(Game) == Live && Live->GetCurrentElements() == 2)) return false;
        TestEqual(TEXT("Session-wide refusal"), API::TryCaptureWithoutAdvancing(Game.World, Snapshot), EQuestSnapshotCaptureResult::Unavailable);
        AddExpectedMessagePlain(TEXT("RequestSave: no quest state available"), EAutomationExpectedMessageFlags::Contains, 3);
        for (const auto& Destination : {B, B, C})
        {
            Command(TEXT("RequestSave"), Destination);
            if (!Verify()) return false;
        }
    }
    else
    {
        for (const auto& Name : {A, B})
        {
            if (!Command(TEXT("HasSave"), Name)) return false;
            auto* File = UGameplayStatics::LoadGameFromSlot(Name + TEXT(".v2"), 0);
            if (!File || !File->IsA(Type)) return false;
            const auto& Saved = *Field->ContainerPtrToValuePtr<FSimpleQuestSaveSnapshot>(File);
            if (Name == A)
            {
                if (!RestoreChecked(*this, Game.World, Saved)) return false;
                TestTrue(TEXT("A resumes after restart"), Graph.Get(Game) && Graph.Get(Game)->GetCurrentElements() == 2);
            }
            else
            {
                AddExpectedMessagePlain(TEXT("Quest snapshot rejected: Missing objective state marker"), EAutomationExpectedMessageFlags::Contains, 1);
                TestFalse(TEXT("B still fails for its original reason"), API::TryApplyQuestSnapshot(Game.World, Saved));
            }
        }
    }
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestSaveDuringColdStart, "SimpleQuest.Save.ColdStartUsesItsOwnSession",
	QuestCompilePublicationTests::Flags)
bool FQuestSaveDuringColdStart::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	const FString Mount = TEXT("/SimpleQuestColdStart") + UniqueName() + TEXT("/");
	const FString Directory = FPaths::ProjectSavedDir() / TEXT("Automation") / UniqueName() / TEXT("");
	FPackageName::RegisterMountPoint(Mount, Directory);
	const auto Fixture = MakeShared<QuestTestFixtures::FCompileFixture>(*(Mount + TEXT("Source")));
	Fixture->Graph->SetQuestlineID(UniqueName());
	const auto Unmount = [Mount, Directory] { FPackageName::UnRegisterMountPoint(Mount, Directory); };
	auto* Start = StartFirst(*Fixture->Graph);
	if (!Start) { Unmount(); return false; }
	AssignMissingPlacementIds(*Fixture->Graph);
	FQuestlineGraphCompiler Compiler;
	if (!Compiler.Compile(Fixture->Graph)) { Unmount(); return false; }
	const FGameplayTag Target = StepTag(*Fixture->Graph, TEXT("First"));
	const FString ColdPackage = Mount + TEXT("Cold");
	const auto Filename = [](const FString& Package)
	{
		return FPackageName::LongPackageNameToFilename(Package, FPackageName::GetAssetPackageExtension());
	};
	const FString SavedSource = Filename(Fixture->Package->GetName());
	const FString SavedCold = Filename(ColdPackage);
	const auto Cleanup = [Fixture, ColdPackage, Unmount]
	{
		if (UPackage* Package = FindPackage(nullptr, *ColdPackage)) ResetLoaders(Package);
		ResetLoaders(Fixture->Package);
		Unmount();
	};
	FSavePackageArgs SaveArgs;
	SaveArgs.TopLevelFlags = RF_Public | RF_Standalone;
	IFileManager::Get().MakeDirectory(*FPaths::GetPath(SavedSource), true);
	if (!TestTrue(TEXT("Write a real package for the cold start"), UPackage::SavePackage(Fixture->Package, Fixture->Graph, *SavedSource, SaveArgs)
		&& IFileManager::Get().Copy(*SavedCold, *SavedSource) == COPY_OK))
	{
		Cleanup();
		return false;
	}
	const TSoftObjectPtr<UQuestlineGraph> Cold(FSoftObjectPath(ColdPackage + TEXT(".") + Fixture->Graph->GetName()));
	if (!TestNull(TEXT("The soft start target begins unloaded"), Cold.Get()))
	{
		Cleanup();
		return false;
	}
	// Reuse the cold package before the first load. A hold can launch a manual restore while capture is draining it.
	// T09. Hold actual load completions, including the inline fast path when the package is resident.
	using FAnswer = TFunction<void()>;
	const auto NestedReply = MakeShared<FAnswer>();
	const auto RetiredReply = MakeShared<FAnswer>();
	const auto Restoring = MakeShared<FQuestWorld>();
	QuestTestFixtures::FCompileFixture Source(*(TEXT("/Temp/") + UniqueName()));
	Source.Graph->SetQuestlineID(UniqueName());
	AssignMissingPlacementIds(*Source.Graph);
	auto* Step = StartFirst(*Source.Graph);
	TArray<UQuestlineNode_Step*> Steps;
	Source.Graph->QuestlineEdGraph->GetNodesOfClass(Steps);
	if (!Step || Steps.Num() != 2 || !Wire(Step, TEXT("Any Outcome"), Steps[1], TEXT("Activate"))
		|| !Compiler.Compile(Source.Graph)) { Cleanup(); return false; }
	USimpleQuestBlueprintLibrary::StartQuestline(Restoring->World, Source.Graph);
	const auto Hold = USimpleQuestBlueprintLibrary::HoldQuestAdvancement(Restoring->World,
		StepTag(*Source.Graph, TEXT("First")), TEXT("Cutscene"));
	const TStrongObjectPtr<UQuestEditingStartObserver> Receiver(NewObject<UQuestEditingStartObserver>());
	Restoring->Instance->GetSubsystem<UQuestManagerSubsystem>()->HoldLoadResponse =
		[NestedReply](FAnswer Answer) { *NestedReply = MoveTemp(Answer); };
	Receiver->FirstStart = [World = Restoring->World, Cold] { USimpleQuestBlueprintLibrary::RestoreQuestline(World, Cold); };
	Restoring->Instance->GetSubsystem<USignalSubsystem>()->SubscribeMessage(StepTag(*Source.Graph, TEXT("Second")),
		Receiver.Get(), &UQuestEditingStartObserver::Observe, FSignalRoutingDefaults::ExactOnly);
	if (!Hold.IsValid() || !Complete(*Restoring, *Source.Graph, TEXT("First"),
		FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved")))) { Cleanup(); return false; }
	TestEqual(TEXT("The successor is held"), Receiver->Starts, 0);
	FSimpleQuestSaveSnapshot Partial;
	const auto Status = USimpleQuestBlueprintLibrary::TryCaptureQuestState(Restoring->World, Partial);
	TestEqual(TEXT("The drain started a cold restore"), Receiver->Starts, 1);
	TestEqual(TEXT("Capture waits for the nested manual restore"), Status, EQuestSnapshotCaptureResult::Busy);
	TestEqual(TEXT("The in-flight snapshot stays invalid"), Partial.Version, FSimpleQuestSaveSnapshot::InvalidVersion);
	const auto Cancelled = MakeShared<FQuestWorld>();
	const auto Accepted = MakeShared<FQuestWorld>();
	if (!Cancelled->World || !Accepted->World)
	{
		Cleanup();
		return false;
	}
	const FString Slot = UniqueName();
	auto* SaveClass = FindObject<UClass>(nullptr, TEXT("/Script/SimpleQuest.QuickStartSaveSubsystem"));
	auto* Save = SaveClass ? Cancelled->Instance->GetSubsystemBase(SaveClass) : nullptr;
	auto* Request = Save ? Save->FindFunction(TEXT("RequestSave")) : nullptr;
	if (!TestNotNull(TEXT("Find the demo's normal save entry point"), Request))
	{
		Cleanup();
		return false;
	}
	const FString Existing = Slot + TEXT("_existing");
	// Make an erroneous rewrite observable even if the test world has not advanced its clock.
	auto* Facts = Cancelled->Instance->GetSubsystem<UWorldStateSubsystem>();
	const auto Marker = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	Facts->RestoreFacts({{Marker, 37}});
	FStructOnScope Previous(Request);
	*FindFProperty<FStrProperty>(Request, TEXT("SlotName"))->ContainerPtrToValuePtr<FString>(Previous.GetStructMemory()) = Existing;
	Save->ProcessEvent(Request, Previous.GetStructMemory());
	TArray<uint8> Before;
	if (!TestTrue(TEXT("A complete save before a request"), UGameplayStatics::LoadDataFromSlot(Before, Existing + TEXT(".v2"), 0)
		&& UGameplayStatics::LoadGameFromMemory(Before) != nullptr)) { Cleanup(); return false; }
	Facts->RestoreFacts({});
	Cancelled->Instance->GetSubsystem<UQuestManagerSubsystem>()->HoldLoadResponse =
		[RetiredReply](FAnswer Answer) { *RetiredReply = MoveTemp(Answer); };
	USimpleQuestBlueprintLibrary::StartQuestline(Cancelled->World, Cold);
	FSimpleQuestSaveSnapshot Snapshot;
	TestEqual(TEXT("An accepted cold start keeps capture busy"), USimpleQuestBlueprintLibrary::TryCaptureQuestState(Cancelled->World, Snapshot),
		EQuestSnapshotCaptureResult::Busy);
	FStructOnScope Arguments(Request);
	*FindFProperty<FStrProperty>(Request, TEXT("SlotName"))->ContainerPtrToValuePtr<FString>(Arguments.GetStructMemory()) = Slot;
	Save->ProcessEvent(Request, Arguments.GetStructMemory());
	Save->ProcessEvent(Request, Previous.GetStructMemory());
	USimpleQuestBlueprintLibrary::ResetQuestState(Cancelled->World);
	USimpleQuestBlueprintLibrary::StartQuestline(Accepted->World, Cold);
	// Asset validation and async completion can span several frames. Wait on the observable
	// outcomes, and only retry Busy. A missing graph on a successful capture must fail immediately.
	const double Deadline = FPlatformTime::Seconds() + 10.0;
	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, Cancelled, Accepted, Restoring, Slot, Target, Cleanup, Cold, Deadline, NestedReply, RetiredReply, Existing, Before, Successor = Steps[1]->QuestGuid]
	{
		const auto* Started = USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(Accepted->World, Target);
		if ((!Started || !*NestedReply || !*RetiredReply) && FPlatformTime::Seconds() < Deadline) return false;
		ON_SCOPE_EXIT
		{
			for (const auto& Name : {Existing, Slot, Slot + TEXT("_live")})
				for (auto Suffix : {TEXT(""),TEXT(".v2")})
					if (UGameplayStatics::DoesSaveGameExist(Name + Suffix,0)) UGameplayStatics::DeleteGameInSlot(Name + Suffix,0);
			Cleanup();
		};
		if (!TestTrue(TEXT("Both loader responses arrived"), !!*NestedReply && !!*RetiredReply)) return true;
		(*RetiredReply)();
		(*NestedReply)();
		FSimpleQuestSaveSnapshot Result;
		const auto Restored = USimpleQuestBlueprintLibrary::TryCaptureQuestState(Restoring->World, Result);
		Cancelled->Instance->GetTimerManager().Tick(0.016f);
		TArray<uint8> After;
		TestTrue(TEXT("Reset preserves previous slot bytes"), UGameplayStatics::LoadDataFromSlot(After, Existing + TEXT(".v2"), 0) && Before == After);
		TestFalse(TEXT("No literal legacy slot"), UGameplayStatics::DoesSaveGameExist(Existing,0));
		TestFalse(TEXT("QuickStart never writes a requested slot from a replacement session"), (UGameplayStatics::DoesSaveGameExist(Slot, 0) || UGameplayStatics::DoesSaveGameExist(Slot + TEXT(".v2"), 0)));
		TestNull(TEXT("The old async callback does not restart the reset session"),
			USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(Cancelled->World, Target));
		TestNotNull(TEXT("An identical request in a separate session does finish"), Started);
		TestEqual(TEXT("Capture resumes after the nested restore"), Restored, EQuestSnapshotCaptureResult::Captured);
		TestTrue(TEXT("The snapshot contains the graph registered by the nested restore"), Result.ActiveGraphs.Contains(Cold.ToSoftObjectPath()));
		bool bFoundSuccessor = false;
		for (const auto& Work : Result.RequiredPlacements)
			bFoundSuccessor |= Work.Value.Placement == Successor && Work.Value.bLive;
		TestTrue(TEXT("The source step survives registering the cold graph"), bFoundSuccessor);
		auto* Class = FindObject<UClass>(nullptr, TEXT("/Script/SimpleQuest.QuickStartSaveSubsystem"));
		auto* Live = Accepted->Instance->GetSubsystemBase(Class);
		auto* Action = Live->FindFunctionChecked(TEXT("RequestSave"));
		FStructOnScope Params(Action);
		*FindFProperty<FStrProperty>(Action, TEXT("SlotName"))->ContainerPtrToValuePtr<FString>(Params.GetStructMemory()) = Slot + TEXT("_live");
		Live->ProcessEvent(Action, Params.GetStructMemory());
		TestNotNull(TEXT("Independent cold start wrote readable bytes"), UGameplayStatics::LoadGameFromSlot(Slot + TEXT("_live.v2"),0));
		TestEqual(TEXT("Capture resumes after all starts finish"), USimpleQuestBlueprintLibrary::TryCaptureQuestState(Accepted->World, Result),
			EQuestSnapshotCaptureResult::Captured);
		return true;
	}));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestIndependentWorldsTest, "SimpleQuest.Runtime.Instances.SharedDefinition",
	QuestCompilePublicationTests::Flags)
bool FQuestIndependentWorldsTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	FCountingGraph Graph;
	if (!Graph.Build()) return false;
	TArray<UQuestlineNode_Step*> Steps;
	Graph.Source.Graph->QuestlineEdGraph->GetNodesOfClass(Steps);
	auto* Selected = Steps.FindByPredicate([&](const auto* Step){ return Step->QuestGuid == Graph.Identity; });
	if (!Selected) return false;
	const FQuestWorld A;
	FQuestPIEDebugChannel Debug;
	ON_SCOPE_EXIT { Debug.Shutdown(); };
	UCountingQuestObjective* First = Graph.Start(A);
	if (!First) return false;
	First->SetCurrentElements(2);
	const auto* Definition = Graph.Source.Graph->GetCompiledNodes().FindRef(Graph.Tag.GetTagName()).Get();
	TestTrue(TEXT("Authoring definition never owns a world"), Definition && !Definition->GetWorld());
	const FGameplayTag Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	{
		const FQuestWorld B;
		const double StartTime = FPlatformTime::Seconds();
		auto* Other = Graph.Start(B);
		const double Elapsed = FPlatformTime::Seconds() - StartTime;
		if (!TestNotNull(TEXT("Second game has its own objective"), Other)) return false;
		AddInfo(FString::Printf(TEXT("Two game instances: graph=%p A=%p B=%p. Second start %.3f ms, live objective class size %d bytes"),
			Graph.Source.Graph, First, Other, Elapsed * 1000., Other->GetClass()->GetStructureSize()));
		TestTrue(TEXT("Same definition, independent activations"), First != Other && Graph.Get(A) == First && Other->GetCurrentElements() == 0);
		TestTrue(TEXT("Second game completes its own step"), Complete(B, *Graph.Source.Graph, TEXT("First"), Solved));
		TestTrue(TEXT("Select first debug world"), Debug.SelectWorld(A.World));
		TestTrue(TEXT("Overlay shows live work in the first world"), Debug.QueryNodeState(*Selected) == EQuestNodeDebugState::Live);
		TestTrue(TEXT("Select second debug world"), Debug.SelectWorld(B.World));
		TestTrue(TEXT("Same editor node shows completion in the second world"), Debug.QueryNodeState(*Selected) == EQuestNodeDebugState::Completed);
		TestTrue(TEXT("Select second debug world"), Debug.SelectWorld(B.World));
		TestEqual(TEXT("Reselecting one world is idempotent"), Debug.GetSessionHistory().Num(), 2);
		TestTrue(TEXT("Select first debug world"), Debug.SelectWorld(A.World));
		USimpleQuestBlueprintLibrary::ResetQuestState(B.World);
		TestNotNull(TEXT("Second game restarts"), Graph.Start(B));
	}

	TestTrue(TEXT("The overlay remains on the surviving world"), Debug.QueryNodeState(*Selected) == EQuestNodeDebugState::Live);
	if (!TestTrue(TEXT("First activation survives second world's shutdown"), Graph.Get(A) == First && First->GetCurrentElements() == 2)) return false;
	TestTrue(TEXT("Third action completes original placement"), Complete(A, *Graph.Source.Graph, TEXT("First"), Solved));
	TestNull(TEXT("No additional activation"), Graph.Get(A));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResolutionOwnerTest, "SimpleQuest.Runtime.Terminal.ExternalResolution", QuestCompilePublicationTests::Flags)
bool FQuestResolutionOwnerTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	FCountingGraph Graph;
	if (!Graph.Build()) return false;
	const auto Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	const FQuestWorld Game;
	TStrongObjectPtr<UCountingQuestObjective> Old(Graph.Start(Game));
	if (!Old) return false;
	auto* State = Game.Instance->GetSubsystem<UQuestStateSubsystem>();
	auto* Facts = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
	const auto Completed = FQuestTagComposer::ResolveStateFactTag(Graph.Tag, EQuestStateLeaf::Completed);
	if (!Completed.IsValid()) return false;
	TStrongObjectPtr<UQuestEditingStartObserver> Added(NewObject<UQuestEditingStartObserver>());
	Game.Instance->GetSubsystem<USignalSubsystem>()->SubscribeRawMessage<FWorldStateFactAddedEvent>(
		Completed, Added.Get(), &UQuestEditingStartObserver::CountFeedback);
	TArray<int32> Counts;
	const auto Watch = Facts->OnAnyFactChanged.AddLambda([&] { Counts.Add(Facts->GetFactValue(Completed)); });
	ON_SCOPE_EXIT { Facts->OnAnyFactChanged.Remove(Watch); };
	USimpleQuestBlueprintLibrary::ResolveQuest(Game.World, Graph.Tag, Solved);
	TestTrue(TEXT("Subscriber sees the first completion"), Counts == TArray<int32>{1});
	TestEqual(TEXT("Completion became present"), Added->TriggerFeedback, 1);
	TestNull(TEXT("External outcome retires the objective"), Graph.Get(Game));
	// Simulate an old async response on the actual retired object.
	if (!CompleteInstance(Old.Get(), Solved)) return false;
	TestEqual(TEXT("Only external resolution recorded"), State->GetResolutionCount(Graph.Tag), 1);
	USimpleQuestBlueprintLibrary::ResolveQuest(Game.World, Graph.Tag, Solved, true);
	TestEqual(TEXT("Explicit override adds one record"), State->GetResolutionCount(Graph.Tag), 2);
	TestEqual(TEXT("Completion projection counts both records"), Facts->GetFactValue(Completed), 2);
	TestTrue(TEXT("Subscriber observes both committed counts once"), Counts == TArray<int32>({1, 2}));
	TestEqual(TEXT("No second presence event"), Added->TriggerFeedback, 1);
	TestNull(TEXT("Override does not restart the objective"), Graph.Get(Game));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestImmediateCycleTest, "SimpleQuest.Runtime.Terminal.ImmediateCycle", QuestCompilePublicationTests::Flags)
bool FQuestImmediateCycleTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	QuestTestFixtures::FCompileFixture Source(*(TEXT("/Temp/") + UniqueName()));
	Source.Graph->SetQuestlineID(UniqueName());
	auto& Root = *Source.Graph->QuestlineEdGraph;
	auto* A = AddNode<UQuestlineNode_AddFact>(Root);
	auto* B = AddNode<UQuestlineNode_AddFact>(Root);
	if (!Wire(EntryOf(Root), TEXT("Entered"), A, TEXT("Enter")) || !Wire(A, TEXT("Forward"), B, TEXT("Enter"))) return false;
	FQuestlineGraphCompiler Compiler;
	if (!TestTrue(TEXT("Finite path compiles"), Compiler.Compile(Source.Graph))) return false;
	const auto Before = Source.Graph->GetCompiledNodes();
	// Loaded or imported assets can bypass the interactive schema.
	B->FindPinChecked(TEXT("Forward"))->MakeLinkTo(A->FindPinChecked(TEXT("Enter")));
	AddExpectedMessagePlain(TEXT("Unconditional forward cycle"), EAutomationExpectedMessageFlags::Contains, 1);
	TestFalse(TEXT("Unconditional cycle breaks compilation"), Compiler.Compile(Source.Graph));
	TestTrue(TEXT("Previous definition is intact"), Before.OrderIndependentCompareEqual(Source.Graph->GetCompiledNodes()));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestActivationSubscriptionTest, "SimpleQuest.Runtime.Wait.Activation", QuestCompilePublicationTests::Flags)
bool FQuestActivationSubscriptionTest::RunTest(const FString&)
{
    using namespace QuestCompilePublicationTests;
    enum class ECase { Default, Explicit, Gate, Positive };
    for (auto Case : {ECase::Default, ECase::Explicit, ECase::Gate, ECase::Positive})
    {
        QuestTestFixtures::FCompileFixture Source(*(TEXT("/Temp/") + UniqueName()));
        auto& Graph = *Source.Graph;
        Graph.SetQuestlineID(UniqueName());
        auto& Root = *Graph.QuestlineEdGraph;
        const auto Tag = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
        auto* Fact = AddNode<UQuestlineNode_PrerequisiteFactTag>(Root);
        Fact->FactTag = Tag;
        auto* Wrapper = AddNode<UQuestlineNode_Quest>(Root);
        Wrapper->NodeLabel = FText::FromString(TEXT("Wrapper"));
        auto& Inner = *Wrapper->GetInnerGraph();
        auto* Step = AddNode<UQuestlineNode_Step>(Inner);
        Step->NodeLabel = FText::FromString(TEXT("First"));
        Step->ObjectiveClass = UCountingQuestObjective::StaticClass();
        if (!Wire(EntryOf(Inner), TEXT("Entered"), Step, TEXT("Activate"))) return false;
        auto* Gate = Case == ECase::Gate ? AddNode<UQuestlineNode_PrereqGate>(Root) : nullptr;
        if (Gate)
        {
            if (!Wire(EntryOf(Root), TEXT("Entered"), Gate, TEXT("Enter"))
                || !Wire(Gate, TEXT("Forward"), Wrapper, TEXT("Activate"))) return false;
        }
        else if (!Wire(EntryOf(Root), TEXT("Entered"), Wrapper, TEXT("Activate"))) return false;
        if (Case == ECase::Positive)
        {
            if (!Wire(Fact, TEXT("Exit"), Wrapper, TEXT("Prerequisites"))) return false;
        }
        else
        {
            auto* Not = AddNode<UQuestlineNode_PrerequisiteNot>(Root);
            if (!Wire(Fact, TEXT("Exit"), Not, TEXT("Condition_0"))
                || !Wire(Not, TEXT("PrereqOut"), Gate ? static_cast<UEdGraphNode*>(Gate) : Wrapper, TEXT("Prerequisites"))) return false;
        }
        FQuestlineGraphCompiler Compiler;
        if (!Compiler.Compile(&Graph)) return false;
        if (Case == ECase::Explicit)
        {
            // Supply the same compiled wrapper with just the downstream policy override.
            using FNodes = TMap<FName, TObjectPtr<UQuestNodeBase>>;
            auto* Nodes = FindFProperty<FMapProperty>(Graph.GetClass(), TEXT("CompiledNodes"))->ContainerPtrToValuePtr<FNodes>(&Graph);
            auto& Definition = Nodes->FindChecked(StepTag(Graph, TEXT("Wrapper")).GetTagName());
            auto* Subscriber = NewObject<UQuestRemovalSubscriber>(&Graph);
            UEngine::CopyPropertiesForUnrelatedObjects(Definition.Get(), Subscriber);
            Definition = Subscriber;
        }
        const FQuestWorld Game;
        auto* Facts = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
        auto* State = Game.Instance->GetSubsystem<UQuestStateSubsystem>();
        const auto Target = StepTag(Graph, TEXT("Wrapper.First"));
        if (Case != ECase::Positive) { Facts->AddFact(Tag); Facts->AddFact(Tag); }
        USimpleQuestBlueprintLibrary::StartQuestline(Game.World, &Graph);
        TestFalse(TEXT("Activation waits for its condition"), Game.IsActive(Graph, TEXT("Wrapper.First")));
        if (Case == ECase::Positive) Facts->AddFact(Tag);
        else
        {
            Facts->RemoveFact(Tag);
            TestEqual(TEXT("One reference still blocks the wrapper"), State->GetEntryCount(Target), 0);
            Facts->RemoveFact(Tag);
        }
        TestEqual(TEXT("Only explicit removal listeners and the positive control start"),
            State->GetEntryCount(Target), Case == ECase::Default ? 0 : 1);
        TestEqual(TEXT("The inner objective belongs to that activation"),
            Game.IsActive(Graph, TEXT("Wrapper.First")), Case != ECase::Default);
    }
    return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestNegatedWaitTest, "SimpleQuest.Runtime.Wait.NegatedCompletion", QuestCompilePublicationTests::Flags)
bool FQuestNegatedWaitTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	QuestTestFixtures::FCompileFixture Source(*(TEXT("/Temp/") + UniqueName()));
	Source.Graph->SetQuestlineID(UniqueName());
	auto& Root = *Source.Graph->QuestlineEdGraph;
	auto* First = StartFirst(*Source.Graph);
	if (!First) return false;
	const auto Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	First->ObjectiveClass = UQuestCompileSolvedObjective::StaticClass();
	First->RefreshOutcomePins();
	First->PrerequisiteGateMode = EPrerequisiteGateMode::GatesCompletion;
	auto* Fact = AddNode<UQuestlineNode_PrerequisiteFactTag>(Root);
	Fact->FactTag = Solved;
	auto* Not = AddNode<UQuestlineNode_PrerequisiteNot>(Root);
	auto* Exit = AddNode<UQuestlineNode_Exit>(Root);
	Exit->OutcomeTag = Solved;
	if (!Wire(Fact, TEXT("Exit"), Not, TEXT("Condition_0")) || !Wire(Not, TEXT("PrereqOut"), First, TEXT("Prerequisites"))
		|| !Wire(First, Solved.GetTagName(), Exit, TEXT("Outcome"))) return false;
	FQuestlineGraphCompiler Compiler;
	if (!Compiler.Compile(Source.Graph)) return false;
	const FQuestWorld Game;
	auto* Facts = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
	auto* State = Game.Instance->GetSubsystem<UQuestStateSubsystem>();
	const auto Identity = Source.Graph->GetIdentityTag();
	Facts->AddFact(Solved);
	Facts->AddFact(Solved);
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Source.Graph);
	if (!TestTrue(TEXT("Step can be played before the condition becomes true"), Complete(Game,*Source.Graph,TEXT("First"),Solved))) return false;
	Facts->RemoveFact(Solved);
	TestEqual(TEXT("One reference remains"), State->GetResolutionCount(Identity), 0);
	Facts->RemoveFact(Solved);
	TestEqual(TEXT("Final removal resumes immediately"), State->GetResolutionCount(Identity), 1);
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestRestoreVersionContract, "SimpleQuest.Save.Schema.ActivePlacement", QuestCompilePublicationTests::Flags)
bool FQuestRestoreVersionContract::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	FCountingGraph Graph(FGuid(0x6E9444F5, 0x55724082, 0x9187BA38, 0x03AF2CC9));
	if (!Graph.Build()) return false;
	{
		const auto File = FPaths::ProjectDir() / TEXT("Scripts/Fixtures/HardQuest-v2.sav");
		TArray<uint8> Original, After;
		if (!FFileHelper::LoadFileToArray(Original, *File)) return false;
		auto* Loaded = UGameplayStatics::LoadGameFromMemory(Original);
		auto* Field = Loaded ? FindFProperty<FStructProperty>(Loaded->GetClass(), TEXT("Snapshot")) : nullptr;
		if (!Field || Field->Struct != FSimpleQuestSaveSnapshot::StaticStruct()) return false;
		const FQuestWorld Archived;
		const auto& Snapshot = *Field->ContainerPtrToValuePtr<FSimpleQuestSaveSnapshot>(Loaded);
		if (Snapshot.Version != 2 || !RestoreChecked(*this, Archived.World, Snapshot)) return false;
		TestTrue(TEXT("Archived v2 progress"), Graph.Get(Archived) && Graph.Get(Archived)->GetCurrentElements() == 2);
		auto Filtered = Snapshot;
		for (auto& Pair : Filtered.ObjectiveStates) Pair.Value.bHasState = false;
		const FQuestWorld Next;
		TestTrue(TEXT("v2 filtered progress survives"), RestoreChecked(*this, Next.World, Filtered)
			&& Graph.Get(Next) && Graph.Get(Next)->GetCurrentElements() == 2);
		TestTrue(TEXT("Historical file unchanged"), FFileHelper::LoadFileToArray(After,*File) && Original == After);
	}
	const FQuestWorld Game;
	auto* First = Graph.Start(Game);
	if (!First) return false;
	First->SetCurrentElements(2);
	const auto Saved = USimpleQuestBlueprintLibrary::CaptureQuestState(Game.World);
	TestEqual(TEXT("New saves use placement input schema v3"), Saved.Version, 3);
	for (int32 Count : {0, 2})
	{
		auto Legacy = Saved;
		Legacy.RequiredPlacements.Reset();
		Legacy.Version = 1;
		for (auto& Pair : Legacy.ObjectiveStates)
		{
			Pair.Value.bHasState = false;
			Pair.Value.CurrentElements = Count;
		}
		const FQuestWorld Previous;
		if (!RestoreChecked(*this, Previous.World, Legacy)) return false;
		auto* Loaded = Graph.Get(Previous);
		TestTrue(TEXT("v1 filtered counter resumes"), Loaded && Loaded->GetCurrentElements() == Count && Loaded->GetMaxElements() == 3);
		auto Written = USimpleQuestBlueprintLibrary::CaptureQuestState(Previous.World);
		const FQuestWorld Again;
		TestTrue(TEXT("Rewritten progress resumes"), RestoreChecked(*this, Again.World, Written) &&
			Graph.Get(Again) && Graph.Get(Again)->GetCurrentElements() == Count);
		for (const auto& Pair : Legacy.ObjectiveStates) TestFalse(TEXT("Input not mutated"), Pair.Value.bHasState);
	}
	{
		auto Ambiguous = Saved;
		for (auto& Pair : Ambiguous.ObjectiveStates) Pair.Value.bHasState = false;
		const FQuestWorld Previous;
		auto* Live = Graph.Start(Previous);
        if (!Live) return false;
        Live->SetCurrentElements(2);
        const auto* Registry = Previous.Instance->GetSubsystem<UQuestStateSubsystem>();
        const auto Session = Registry->GetSessionGeneration();
		TestFalse(TEXT("Missing v3 marker refused"), USimpleQuestBlueprintLibrary::TryApplyQuestSnapshot(Previous.World, Ambiguous));
		FSimpleQuestSaveSnapshot Refused;
        // 		TestTrue(TEXT("Ambiguous state cannot be overwritten"),
        // 			USimpleQuestBlueprintLibrary::TryCaptureWithoutAdvancing(Previous.World, Refused) != EQuestSnapshotCaptureResult::Captured);
        // 		TestTrue(TEXT("Refusal keeps previous instance"), Graph.Get(Previous) == Live);
        TestEqual(TEXT("Ambiguous input blocks every destination until recovery"),
            USimpleQuestBlueprintLibrary::TryCaptureWithoutAdvancing(Previous.World, Refused), EQuestSnapshotCaptureResult::Unavailable);
        TestEqual(TEXT("Strict result cannot be written"), Refused.Version, FSimpleQuestSaveSnapshot::InvalidVersion);
        TestEqual(TEXT("Legacy C++ capture cannot escape the refusal"), Registry->CaptureSnapshot().Version, FSimpleQuestSaveSnapshot::InvalidVersion);
        TestEqual(TEXT("Blueprint capture also refuses"), USimpleQuestBlueprintLibrary::TryCaptureQuestState(Previous.World, Refused),
            EQuestSnapshotCaptureResult::Unavailable);
        TestTrue(TEXT("No replacement or lost progress"), Registry->GetSessionGeneration() == Session
            && Graph.Get(Previous) == Live && Live->GetCurrentElements() == 2);
		TestTrue(TEXT("Valid retry restores the original count"), RestoreChecked(*this, Previous.World, Saved) &&
			Graph.Get(Previous) && Graph.Get(Previous)->GetCurrentElements() == 2);
        TestEqual(TEXT("Recovery reopens capture"), USimpleQuestBlueprintLibrary::TryCaptureWithoutAdvancing(Previous.World, Refused),
            EQuestSnapshotCaptureResult::Captured);
        TestFalse(TEXT("Refuse the malformed input again"), USimpleQuestBlueprintLibrary::TryApplyQuestSnapshot(Previous.World, Ambiguous));
        USimpleQuestBlueprintLibrary::ResetQuestState(Previous.World);
        TestEqual(TEXT("Explicit reset also reopens capture"), USimpleQuestBlueprintLibrary::TryCaptureWithoutAdvancing(Previous.World, Refused),
            EQuestSnapshotCaptureResult::Captured);
	}
	const auto HoldA = USimpleQuestBlueprintLibrary::HoldQuestAdvancement(Game.World, Graph.Tag, TEXT("A"), true);
	const auto HoldB = USimpleQuestBlueprintLibrary::HoldQuestAdvancement(Game.World, Graph.Tag, TEXT("B"), true);
	FSimpleQuestSaveSnapshot Strict;
	for (const auto& Hold : {HoldA, HoldB})
	{
		TestEqual(TEXT("Strict capture preserves holds"), USimpleQuestBlueprintLibrary::TryCaptureWithoutAdvancing(Game.World, Strict), EQuestSnapshotCaptureResult::Busy);
		TestEqual(TEXT("Busy does not leave a writable result"), Strict.Version, FSimpleQuestSaveSnapshot::InvalidVersion);
		USimpleQuestBlueprintLibrary::ReleaseQuestAdvancement(Game.World, Hold);
	}
	TestEqual(TEXT("Release allows strict capture"), USimpleQuestBlueprintLibrary::TryCaptureWithoutAdvancing(Game.World, Strict), EQuestSnapshotCaptureResult::Captured);
	TestTrue(TEXT("Capture preserves the exact activation"), First == Graph.Get(Game) && First->GetCurrentElements() == 2);
	auto Unknown = Saved;
	Unknown.Version = 99;
	TestFalse(TEXT("Future version refused before replacement"), USimpleQuestBlueprintLibrary::TryApplyQuestSnapshot(Game.World, Unknown));
	TestTrue(TEXT("Refusal leaves original activation"), Graph.Get(Game) == First);
	for (const bool Extended : {false, true})
	{
		auto Legacy = Saved;
		Legacy.Version = 1;
		if (Extended) for (const auto& Work : Legacy.RequiredPlacements) Legacy.RequiredSteps.Add(Work.Key, Work.Value.Route);
		Legacy.RequiredPlacements.Reset();
		const FQuestWorld Previous;
		USimpleQuestBlueprintLibrary::RestoreQuestState(Previous.World, Legacy);
		FString Reason;
		TestTrue(TEXT("Earlier reader contract restores scoped progress"), Graph.Get(Previous) && Graph.Get(Previous)->GetCurrentElements() == 2
			&& USimpleQuestBlueprintLibrary::IsQuestRestoreComplete(Previous.World, Reason));
	}
	const FQuestWorld Other;
	// HQ-PHASE. A synchronous subscriber must see pending work before the first notification.
	auto* StateDuringLoad = Other.Instance->GetSubsystem<UQuestStateSubsystem>();
	bool Notified = false;
	bool Premature = false;
	const auto Listener = StateDuringLoad->OnAnyRegistryChanged.AddLambda([&]
	{
		Notified = true;
		FString During;
		Premature |= USimpleQuestBlueprintLibrary::IsQuestRestoreComplete(Other.World, During);
	});
	USimpleQuestBlueprintLibrary::TryApplyQuestSnapshot(Other.World, Saved, false);
	StateDuringLoad->OnAnyRegistryChanged.Remove(Listener);
	TestTrue(TEXT("Restore not complete inside registry notifications"), Notified && !Premature);
	USimpleQuestBlueprintLibrary::RestoreQuestGraphs(Other.World);
	if (!TestTrue(TEXT("Restore in another session resumes 2/3"), Graph.Get(Other) && Graph.Get(Other)->GetCurrentElements() == 2)) return false;
	// Simulate a shipped replacement under the old routing name, without asking
	// the authoring compiler to approve an identity collision.
	auto* Published = Graph.Source.Graph->GetCompiledNodes().FindRef(Graph.Tag.GetTagName()).Get();
	auto* Guid = FindFProperty<FStructProperty>(Published->GetClass(), TEXT("QuestContentGuid"));
	if (!TestNotNull(TEXT("Placement identity on disk"), Guid)) return false;
	*Guid->ContainerPtrToValuePtr<FGuid>(Published) = FGuid::NewGuid();
	const FQuestWorld Changed;
	USimpleQuestBlueprintLibrary::RestoreQuestState(Changed.World, Saved);
	FSimpleQuestSaveSnapshot Lossy;
	TestTrue(TEXT("Missing original placement blocks a lossy save"),
		USimpleQuestBlueprintLibrary::TryCaptureQuestState(Changed.World, Lossy) != EQuestSnapshotCaptureResult::Captured);
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestResumeAfterExit, "SimpleQuest.Save.Schema.Continuation", QuestCompilePublicationTests::Flags)
bool FQuestResumeAfterExit::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	FString Arg, Mode, Token;
	FGuid Key = FGuid::NewGuid();
	if (FParse::Value(FCommandLine::Get(), TEXT("QuestProbe="), Arg) &&
		(!Arg.Split(TEXT(":"), &Mode, &Token) || (Mode != TEXT("Write") && Mode != TEXT("Read"))
			|| !FGuid::ParseExact(Token, EGuidFormats::Digits, Key))) return false;
	const FString Path = FPaths::ProjectSavedDir() / TEXT("Automation") / (TEXT("Continuation_") + Key.ToString() + TEXT(".sav"));
	FCountingGraph Graph(Key);
	if (!Graph.Build()) return false;
	const auto Outcome = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	auto Finish = [&](const FQuestWorld& Game)
	{
		auto* Objective = Graph.Get(Game);
		if (!TestTrue(TEXT("Two actions before the final one"), Objective && Objective->GetCurrentElements() == 2)) return false;
		if (!CompleteInstance(Objective, Outcome)) return false;
		return TestEqual(TEXT("Exactly one resolution"), Game.Instance->GetSubsystem<UQuestStateSubsystem>()->GetResolutionCount(Graph.Tag), 1);
	};
	auto* Type = FindObject<UClass>(nullptr, TEXT("/Script/SimpleQuest.QuickStartSaveGame"));
	const auto* Field = Type ? FindFProperty<FStructProperty>(Type, TEXT("Snapshot")) : nullptr;
	if (!TestTrue(TEXT("The sample uses the public snapshot type"), Field && Field->Struct == FSimpleQuestSaveSnapshot::StaticStruct())) return false;
	TArray<uint8> Bytes;
	if (Mode != TEXT("Read"))
	{
		const FQuestWorld Game;
		auto* Objective = Graph.Start(Game);
		if (!Objective) return false;
		Objective->SetCurrentElements(2);
		auto* Save = UGameplayStatics::CreateSaveGameObject(Type);
		if (!Save) return false;
		auto& Data = *Field->ContainerPtrToValuePtr<FSimpleQuestSaveSnapshot>(Save);
		if (USimpleQuestBlueprintLibrary::TryCaptureWithoutAdvancing(Game.World, Data) != EQuestSnapshotCaptureResult::Captured ||
			!UGameplayStatics::SaveGameToMemory(Save, Bytes) || !Finish(Game)) return false;
		if (Mode == TEXT("Write")) return FFileHelper::SaveArrayToFile(Bytes, *Path, &IFileManager::Get(), FILEWRITE_NoReplaceExisting);
	}
	else if (!FFileHelper::LoadFileToArray(Bytes, *Path)) return false;
	auto* Loaded = UGameplayStatics::LoadGameFromMemory(Bytes);
	if (!TestTrue(TEXT("A real SaveGame was deserialized"), Loaded && Loaded->IsA(Type))) return false;
	const FQuestWorld Resumed;
	const auto& Snapshot = *Field->ContainerPtrToValuePtr<FSimpleQuestSaveSnapshot>(Loaded);
	for (int32 Repeat = 0; Repeat < 2; ++Repeat)
	{
		USimpleQuestBlueprintLibrary::RestoreQuestState(Resumed.World, Snapshot);
		FString Reason;
		if (!USimpleQuestBlueprintLibrary::IsQuestRestoreComplete(Resumed.World, Reason))
		{
			AddError(TEXT("Checkpoint did not settle: ") + Reason);
			return false;
		}
		if (!Finish(Resumed)) return false;
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestStartOwnershipTest, "SimpleQuest.Ownership.StartReservation", QuestCompilePublicationTests::Flags)
bool FQuestStartOwnershipTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FCountingGraph Setup;
	if (!Setup.Build(UQuestEditingObjectiveProbe::StaticClass(), false)) return false;
	const FQuestWorld Game;
	API::StartQuestline(Game.World, Setup.Source.Graph);
	const auto Tag = StepTag(*Setup.Source.Graph, TEXT("First"));
	auto* State = Game.Instance->GetSubsystem<UQuestStateSubsystem>();
	API::DeactivateQuest(Game.World, Tag);
	const int32 Entries = State->GetEntryCount(Tag);
	const int32 Starts = UQuestEditingObjectiveProbe::Activations;
	const auto Removed = FQuestTagComposer::ResolveStateFactTag(Tag, EQuestStateLeaf::Deactivated);
	TStrongObjectPtr<UQuestEditingStartObserver> Observer(NewObject<UQuestEditingStartObserver>());
	bool bReentered = false;
	Observer->FirstStart = [&] { bReentered = true; API::ActivateQuest(Game.World, Tag); };
	Game.Instance->GetSubsystem<USignalSubsystem>()->SubscribeMessage(Removed, Observer.Get(),
		&UQuestEditingStartObserver::ObserveFactRemoved, FSignalRoutingDefaults::ExactOnly);
	API::ActivateQuest(Game.World, Tag);
	TestTrue(TEXT("The observer really tried the same start"), bReentered);
	TestEqual(TEXT("One arrival"), State->GetEntryCount(Tag) - Entries, 1);
	TestEqual(TEXT("One objective"), UQuestEditingObjectiveProbe::Activations - Starts, 1);
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestOwnershipRoundTripTest, "SimpleQuest.Ownership.RoundTrip", QuestCompilePublicationTests::Flags)
bool FQuestOwnershipRoundTripTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FPlacementGraphs Layout;
	if (!Layout.Build(true)) return false;
	auto& [Child, Left, Right] = Layout;
	const FQuestWorld Game;
	const TArray<UQuestlineGraph*> Roots{Child.Graph, Left.Graph, Right.Graph};
	const TArray<FGameplayTag> Tags{StepTag(*Child.Graph, TEXT("First")), StepTag(*Left.Graph, TEXT("Placement.First")),
		StepTag(*Right.Graph, TEXT("Placement.First"))};
	for (int32 Index = 0; Index < Roots.Num(); ++Index)
	{
		FQuestObjectiveActivationParams Input;
		Input.Config.NumElementsRequired = 31 + Index;
		API::StartQuestline(Game.World, Roots[Index], Input);
	}
	const auto Check = [&](const FQuestWorld& Session)
	{
		for (int32 Index = 0; Index < Roots.Num(); ++Index)
		{
			auto* Current = Cast<UQuestEditingObjectiveProbe>(API::GetActiveObjectiveForTag(Session.World, Tags[Index]));
			if (TestNotNull(TEXT("Live placement"), Current))
			{
				TestEqual(TEXT("Exact placement"), Current->GetOwningStepTag(), Tags[Index]);
				TestEqual(TEXT("Each placement owns its input"), Current->ReceivedCount, 31 + Index);
			}
		}
	};
	Check(Game);
	if (!TestTrue(TEXT("One group key names multiple owners"),
		Game.Instance->GetSubsystem<UQuestStateSubsystem>()->ResolveCanonicalTags(Tags[0]).Num() > 1)) return false;
	API::ResetQuestRunState(Game.World, Tags[0]);
	Check(Game);
	const auto Data = API::CaptureQuestState(Game.World);
	const FQuestWorld Next;
	if (!RestoreChecked(*this, Next.World, Data)) return false;
	Check(Next);
	auto* Before = API::GetActiveObjectiveForTag(Next.World, Tags[0]);
	API::RestoreQuestline(Next.World, Child.Graph);
	TestTrue(TEXT("Repeated attachment keeps the same instance"), Before && Before == API::GetActiveObjectiveForTag(Next.World, Tags[0]));
	const auto Recaptured = API::CaptureQuestState(Next.World);
	TestEqual(TEXT("Repeated attachment preserves all obligations"), Recaptured.RequiredPlacements.Num(), 3);
	const FQuestWorld Again;
	if (RestoreChecked(*this, Again.World, Recaptured)) Check(Again);
	API::EndQuestlineRun(Next.World, Child.Graph);
	TestNull(TEXT("The stopped placement cannot borrow a linked target"), API::GetActiveObjectiveForTag(Next.World, Tags[0]));
	TestNotNull(TEXT("Independent sibling survives"), API::GetActiveObjectiveForTag(Next.World, Tags[1]));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestSignalOwnership, "SimpleQuest.Ownership.SignalDelivery", QuestCompilePublicationTests::Flags)
bool FQuestSignalOwnership::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FCountingGraph Graph;
	if (!Graph.Build()) return false;
	for (bool Replace : {false,true})
	{
		const FQuestWorld Game;
		auto* Signals = Game.Instance->GetSubsystem<USignalSubsystem>();
		TStrongObjectPtr<UQuestEditingStartObserver> First(NewObject<UQuestEditingStartObserver>()), Second(NewObject<UQuestEditingStartObserver>());
		if (Replace) First->FirstStart = [&] { API::ResetQuestState(Game.World); };
		for (auto* Receiver : {First.Get(), Second.Get()})
			Signals->SubscribeMessage(Graph.Tag, Receiver, &UQuestEditingStartObserver::Observe, FSignalRoutingDefaults::ExactOnly);
		Graph.Start(Game);
		TestEqual(TEXT("First delivery"), First->Starts, 1);
		TestEqual(TEXT("The next recipient must still belong to this session"), Second->Starts, Replace ? 0 : 1);
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestReplayOwnership, "SimpleQuest.Ownership.LateObserver", QuestCompilePublicationTests::Flags)
bool FQuestReplayOwnership::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	FCountingGraph Graph;
	if (!Graph.Build()) return false;
	for (bool Async : {false, true})
	for (bool Cancel : {false,true})
	{
		const FQuestWorld Game;
		if (!Graph.Start(Game)) return false;
		AActor* Owner = Game.World->SpawnActor<AActor>();
		auto* Observer = NewObject<UQuestObserverComponent>(Owner);
		FObservedQuestEventSettings Settings;
		Settings.bObserveActivated = true;
		Observer->AddObservedTag(Graph.Tag, Settings);
		TStrongObjectPtr<UQuestEditingStartObserver> Events(NewObject<UQuestEditingStartObserver>());
		bool SawActivation = false;
		Events->FirstStart = [&]
		{
			SawActivation = true;
			if (Cancel) USimpleQuestBlueprintLibrary::DeactivateQuest(Game.World, Graph.Tag);
		};
		if (Async)
		{
			TStrongObjectPtr<UQuestLifecycleObserver> Watch(NewObject<UQuestLifecycleObserver>());
			Watch->InitFromFactory(Game.World, Graph.Tag, static_cast<int32>(EQuestEventTypes::Activated)
				| static_cast<int32>(EQuestEventTypes::Started), FSignalRoutingDefaults::ExactOnly);
			Watch->OnActivated.AddDynamic(Events.Get(), &UQuestEditingStartObserver::OnObservedActivation);
			Watch->OnStarted.AddDynamic(Events.Get(), &UQuestEditingStartObserver::OnObservedStart);
			Watch->Activate();
			Game.World->GetTimerManager().Tick(0.01f);
			Watch->Cancel();
		}
		else
		{
			Observer->OnQuestActivated.AddDynamic(Events.Get(), &UQuestEditingStartObserver::OnObservedActivation);
			Observer->OnQuestStarted.AddDynamic(Events.Get(), &UQuestEditingStartObserver::OnObservedStart);
			Owner->AddInstanceComponent(Observer);
			Observer->RegisterComponent();
			if (!Observer->HasBeenInitialized()) static_cast<UActorComponent*>(Observer)->InitializeComponent();
			if (!Owner->HasActorBegunPlay()) Owner->DispatchBeginPlay();
			Game.World->GetTimerManager().Tick(0.01f);
		}
		TestTrue(TEXT("Catch-up ran"), SawActivation);
		TestEqual(TEXT("No stale Started after cancellation"), Events->Starts, Cancel ? 0 : 1);
		TestTrue(TEXT("Live state agrees"), (Graph.Get(Game) != nullptr) != Cancel);
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestContributionOwnership, "SimpleQuest.Ownership.Contributions", QuestCompilePublicationTests::Flags)
bool FQuestContributionOwnership::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FCountingGraph Graph;
	if (!Graph.Build()) return false;
	const FQuestWorld Game;
	if (!Graph.Start(Game)) return false;
	const auto Live = FQuestTagComposer::ResolveStateFactTag(Graph.Tag, EQuestStateLeaf::Live);
	const auto Plain = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	auto* Facts = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
	auto Snapshot = API::CaptureQuestState(Game.World);
	if (!TestEqual(TEXT("Single writer"), Snapshot.WorldFacts.FindRef(Live), 1)) return false;
	Facts->AddFact(Live);
	TestEqual(TEXT("No public write of a derived fact"), Facts->GetFactValue(Live), 1);
	Facts->ClearFact(Live);
	TestTrue(TEXT("The owner alone can revoke it"), Facts->HasFact(Live));
	// Facts->RestoreFacts({{Plain, 2}});
	Facts->RestoreSharedFacts({{Plain, 2}});
	TestTrue(TEXT("Bulk update preserves the derived state"), Facts->HasFact(Live));
	TestEqual(TEXT("Ordinary data is writable"), Facts->GetFactValue(Plain), 2);
	for (int32 Count : {0, 2})
	{
		const FQuestWorld Fresh;
		Snapshot.WorldFacts.Add(Live, Count);
		API::RestoreQuestState(Fresh.World, Snapshot);
		FString Reason;
		TestFalse(TEXT("Missing and extra contributions both prevent readiness"), API::IsQuestRestoreComplete(Fresh.World, Reason));
		TestFalse(TEXT("Readiness failure explains the mismatch"), Reason.IsEmpty());
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestRevokedAuthorityTest, "SimpleQuest.Ownership.Revocation", QuestCompilePublicationTests::Flags)
bool FQuestRevokedAuthorityTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FCountingGraph A, B;
	if (!A.Build(UQuestEditingObjectiveProbe::StaticClass()) || !B.Build()) return false;
	const FQuestWorld Game;
	auto* Step = Cast<UQuestEditingObjectiveProbe>(A.Start(Game));
	if (!Step) return false;
	TStrongObjectPtr<UQuestEditingObjectiveProbe> Retained(Step);
	bool Cleanup = false;
	Step->OnInterruptedDeactivation = [&] { Cleanup = true; B.Start(Game); };
	Step->SetCurrentElements(1);
	if (!TestEqual(TEXT("Control sets live progress before interruption"), Step->GetCurrentElements(), 1)) return false;
	auto* Watch = NewObject<UQuestEditingProgressObserver>();
	Watch->Watch(*Step);
	auto Progress = Step->CaptureObjectiveState();
	Progress.CurrentElements = 9;
	Step->RestoreObjectiveState(Progress);
	TestEqual(TEXT("A live restore clamps the old payload"), Step->GetCurrentElements(), Step->GetMaxElements());
	Progress.CurrentElements = 2;
	Step->RestoreObjectiveState(Progress);
	TestEqual(TEXT("An existing consumer can restore a live counter"), Step->GetCurrentElements(), 2);
	TestEqual(TEXT("Restoring does not announce progress"), Watch->DirectProgress, 0);
	Step->DispatchTryCompleteObjective({});
	TestEqual(TEXT("A direct trigger reaches the live objective"), Step->Triggers, 1);
	Step->SetCurrentElements(1);
	API::DeactivateQuest(Game.World, A.Tag);
	TestTrue(TEXT("Author cleanup was called"), Cleanup);
	TestNull(TEXT("Cleanup cannot issue gameplay commands"), B.Get(Game));
	Step->DispatchTryCompleteObjective({});
	TestEqual(TEXT("Keeping a UObject alive does not keep its authority"), Step->Triggers, 1);
	Step->SetCurrentElements(0);
	TestEqual(TEXT("An old progress callback cannot edit retired state"), Step->GetCurrentElements(), 1);
	Step->RestoreObjectiveState(Progress);
	TestEqual(TEXT("Retired state cannot be rewritten by a load callback"), Step->GetCurrentElements(), 1);
	for (FName Field : {FName(TEXT("CurrentElements")), FName(TEXT("MaxElements"))})
	{
		const auto* Property = FindFProperty<FIntProperty>(UCountingQuestObjective::StaticClass(), Field);
		TestTrue(TEXT("Legacy Blueprint progress setters remain usable"),
			Property && Property->HasAllPropertyFlags(CPF_BlueprintVisible) && !Property->HasAnyPropertyFlags(CPF_BlueprintReadOnly));
	}
	TestNotNull(TEXT("A fresh gameplay command works"), B.Start(Game));
	// The old public game-adapter path remains valid outside the revoked callback.
	API::ResetQuestState(Game.World);
	TestNull(TEXT("Public reset releases the original run"), B.Get(Game));
	TestNotNull(TEXT("Public Reset + Start reaches a replacement"), A.Start(Game));
	TestNull(TEXT("The previous activation did not resume"), B.Get(Game));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestMissingProgressTest, "SimpleQuest.Ownership.RequiredProgress", QuestCompilePublicationTests::Flags)
bool FQuestMissingProgressTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FCountingGraph Graph;
	if (!Graph.Build()) return false;
	const FQuestWorld Game;
	auto* Objective = Graph.Start(Game);
	if (!Objective) return false;
	Objective->SetCurrentElements(2);
	auto Data = API::CaptureQuestState(Game.World);
	if (!TestEqual(TEXT("Progress present"), Data.ObjectiveStates.Num(), 1)) return false;
	const FQuestWorld Healthy;
	if (!RestoreChecked(*this, Healthy.World, Data)) return false;
	TestTrue(TEXT("Control restores 2/3"), Graph.Get(Healthy) && Graph.Get(Healthy)->GetCurrentElements() == 2);
	// A v3 record is not admissible unless its exact placement declares the work.
	// Every failure must precede replacing the live world, including surplus records.
	for (int32 Kind = 0; Kind != 5; ++Kind)
	{
		auto Candidate = Data;
		const auto Key = FGuid::NewGuid();
		switch (Kind)
		{
		case 0: Candidate.DeferredActivations.Add(Key); break;
		case 1: Candidate.DeferredEntryQueues.Add(Key); break;
		case 2: Candidate.DeferredCompletions.Add(Key); break;
		case 3: Candidate.ObjectiveStates.Add(Key); break;
		case 4: Candidate.ObjectiveStates.Add(Key).bHasState = true; break;
		}
		const FQuestWorld Active;
		auto* Original = Graph.Start(Active);
		if (!Original) return false;
		Original->SetCurrentElements(1);
		const auto Message = FString::Printf(TEXT("Surplus work kind %d rejected before commit"), Kind);
		TestFalse(Message, API::TryApplyQuestSnapshot(Active.World, Candidate, false));
		TestTrue(Message + TEXT(" preserves owner"), Graph.Get(Active) == Original && Original->GetCurrentElements() == 1);
	}
	Data.ObjectiveStates.Reset();
	const FQuestWorld Broken;
	API::RestoreQuestState(Broken.World, Data);
	FString Reason;
	TestFalse(TEXT("A live counting objective cannot silently resume at zero"), API::IsQuestRestoreComplete(Broken.World, Reason));
	TestFalse(TEXT("Failure identifies the missing progress"), Reason.IsEmpty());
	FCountingGraph Previous;
	if (!Previous.Build()) return false;
	auto* Live = Previous.Start(Game);
	if (!Live) return false;
	Live->SetCurrentElements(1);
	TestFalse(TEXT("Reject incomplete data before replacing an active session"), API::TryApplyQuestSnapshot(Game.World, Data, false));
	TestTrue(TEXT("Rejecting a damaged slot preserves the previous objective and progress"),
		Previous.Get(Game) == Live && Live->GetCurrentElements() == 1);
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestEarlyGiverTest, "SimpleQuest.Ownership.OfferAdmission", QuestCompilePublicationTests::Flags)
bool FQuestEarlyGiverTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FCountingGraph Graph;
	auto* First = StartFirst(*Graph.Source.Graph);
	if (!First) return false;
	const auto Required = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	auto* Condition = AddNode<UQuestlineNode_PrerequisiteFactTag>(*Graph.Source.Graph->QuestlineEdGraph);
	Condition->FactTag = Required;
	if (!Wire(Condition, TEXT("Exit"), First, TEXT("Prerequisites"))) return false;
	First->ObjectiveClass = UCountingQuestObjective::StaticClass();
	AssignMissingPlacementIds(*Graph.Source.Graph);
	FQuestlineGraphCompiler Compiler;
	if (!Compiler.Compile(Graph.Source.Graph)) return false;
	const auto Tag = StepTag(*Graph.Source.Graph, TEXT("First"));
	const FQuestWorld Game;
	// T08. Existing subclasses assign the protected container between serialized edits.
	{
		auto* Legacy = NewObject<UQuestLegacyOfferProbe>(Game.World->SpawnActor<AActor>());
		const auto Other = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Channel.QuestTrigger"));
		FGameplayTagContainer Offers(Tag);
		Offers.AddTag(Other);
		Legacy->AddTagsToGive(Offers);
		Offers.RemoveTag(Other);
		Offers.AddTag(Required);
		Legacy->Assign(Offers);
		USimpleCoreObserverComponent* Cleanup = Legacy;
		TestEqual(TEXT("Remove only the requested legacy offer"), Cleanup->RemoveTags({Tag}), 1);
		TestEqual(TEXT("Cleanup preserves current offers in order"), Legacy->GetOfferOrder(), TArray<FGameplayTag>{Required});
	}
	AActor* NPC = Game.World->SpawnActor<AActor>();
	auto* Giver = NewObject<UQuestGiverComponent>(NPC);
	Giver->AddTagsToGive(FGameplayTagContainer(Tag));
	NPC->AddInstanceComponent(Giver);
	Giver->RegisterComponent();
	if (!Giver->HasBeenInitialized()) static_cast<UActorComponent*>(Giver)->InitializeComponent();
	if (!NPC->HasActorBegunPlay()) NPC->DispatchBeginPlay();
	Game.World->GetTimerManager().Tick(0.01f);
	auto* Facts = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
	const auto Pending = FQuestTagComposer::ResolveStateFactTag(Tag, EQuestStateLeaf::PendingGiver);
	TStrongObjectPtr<UQuestEditingStartObserver> Early(NewObject<UQuestEditingStartObserver>());
	bool Asked = false;
	Early->FirstStart = [&] { Asked = true; Giver->GiveAllQuests(); };
	Game.Instance->GetSubsystem<USignalSubsystem>()->SubscribeMessage(Pending, Early.Get(),
		&UQuestEditingStartObserver::ObserveFact, FSignalRoutingDefaults::ExactOnly);
	API::StartQuestline(Game.World, Graph.Source.Graph);
	TestTrue(TEXT("NPC attempted acceptance during offer notification"), Asked);
	Facts->AddFact(Required);
	TestTrue(TEXT("Prerequisite only enables the existing offer"), Facts->HasFact(Pending));
	TestNull(TEXT("The early attempt did not reserve delivery"), API::GetActiveObjectiveForTag(Game.World, Tag));
	Giver->GiveAllQuests();
	TestNotNull(TEXT("A new player request accepts it"), API::GetActiveObjectiveForTag(Game.World, Tag));
	API::ResetQuestState(Game.World);
	API::StartQuestline(Game.World, Graph.Source.Graph);
	Facts->AddFact(Required);
	FQuestObjectiveActivationParams PlayerRequest;
	PlayerRequest.Instigator = Game.World->SpawnActor<AActor>();
	Giver->GiveQuest(Tag, PlayerRequest);
	const auto* Live = API::GetActiveObjectiveForTag(Game.World, Tag);
	TestTrue(TEXT("The giver owns the acknowledgement even with an explicit player instigator"), Giver->GetGivenQuests().HasTagExact(Tag));
	const auto* State = Game.Instance->GetSubsystem<UQuestStateSubsystem>();
	TestTrue(TEXT("History remembers the actual giver and the player independently"), State->GetLastGiverActor(Tag) == NPC &&
		State->GetLastInstigatorActor(Tag) == PlayerRequest.Instigator.Get());
	const auto* Step = Live ? Live->GetTypedOuter<UQuestStep>() : nullptr;
	TestTrue(TEXT("The original instigator is still the player"), Step &&
		Step->GetReceivedRuntimeContext().IncomingParams.Instigator == PlayerRequest.Instigator);
	Facts->RemoveFact(Required);
	TestTrue(TEXT("Removing the offer condition does not revoke accepted work"), Live && Live == API::GetActiveObjectiveForTag(Game.World, Tag));
	FSimpleQuestSaveSnapshot Accepted;
	if (API::TryCaptureWithoutAdvancing(Game.World, Accepted) != EQuestSnapshotCaptureResult::Captured) return false;
	if (!RestoreChecked(*this, Game.World, Accepted)) return false;
	TestNotNull(TEXT("An accepted objective survives without the offer condition"), API::GetActiveObjectiveForTag(Game.World, Tag));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestReplyLifetimeTest, "SimpleQuest.Ownership.ReplyLifetime", QuestCompilePublicationTests::Flags)
bool FQuestReplyLifetimeTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FCountingGraph Graph;
	SetReplay(*Graph.Source.Graph, true);
	if (!Graph.Build()) return false;
	const FQuestWorld Game, Other;
	auto* Manager = Game.Instance->GetSubsystem<UQuestManagerSubsystem>();
	auto* Foreign = Other.Instance->GetSubsystem<UQuestManagerSubsystem>();
	for (const bool bReset : {false, true})
	{
		if (!TestNotNull(TEXT("First activation"), Graph.Start(Game))) return false;
		const auto Old = Manager->PrepareCancellation(Graph.Tag);
		if (!TestTrue(TEXT("An activation owns a cancellation"), Old.IsValid())) return false;
		if (bReset) API::ResetQuestState(Game.World);
		else API::EndQuestlineRun(Game.World, Graph.Source.Graph);
		auto* Replacement = Graph.Start(Game);
		if (!TestNotNull(TEXT("Replacement activation"), Replacement)) return false;
		TestFalse(TEXT("Stale reply"), Manager->SubmitReply(Old));
		auto Fresh = Manager->PrepareCancellation(Graph.Tag);
		TestFalse(TEXT("Other game instance"), Foreign->SubmitReply(Fresh));
		TestTrue(TEXT("The current activation survives"), Graph.Get(Game) == Replacement);
		TestTrue(TEXT("Fresh reply accepted"), Manager->SubmitReply(Fresh));
		TestFalse(TEXT("Duplicate reply refused"), Manager->SubmitReply(Fresh));
		TestNull(TEXT("Only fresh reply cancelled the target"), Graph.Get(Game));
		API::ResetQuestState(Game.World);
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestGrantContractTest, "SimpleQuest.Ownership.RewardDelivery", QuestCompilePublicationTests::Flags)
bool FQuestGrantContractTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	enum class ECase { Apply, Last, None, Two, Reject, Partial, ResetAfter, Broadcast, MissingType, OptionalMissingType, Empty, ResetOnFailure };
	const auto XP = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Reward.Experience"));
	const auto Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	FGameplayTag Subtype;
	const FScopedFixtureGameplayTags Tags(TEXT("SimpleQuest"), TEXT("SimpleQuest"),
		{{Subtype, TEXT("SimpleQuest.Reward.Experience.AutomationChild")}});
	for (bool Final : {false, true})
	for (auto Mode : {ECase::Apply, ECase::Last, ECase::None, ECase::Two, ECase::Reject, ECase::Partial, ECase::ResetAfter, ECase::Broadcast, ECase::MissingType, ECase::OptionalMissingType, ECase::Empty, ECase::ResetOnFailure})
	{
		const bool MissingType = Mode == ECase::MissingType || Mode == ECase::ResetOnFailure;
		const bool Invalid = MissingType || Mode == ECase::OptionalMissingType;
		if (Final && (Invalid || Mode == ECase::Empty)) continue;
		QuestTestFixtures::FCompileFixture Fixture(*(TEXT("/Temp/") + UniqueName()));
		Fixture.Graph->SetQuestlineID(UniqueName());
		UEdGraph& Graph = *Fixture.Graph->QuestlineEdGraph;
		auto* First = StartFirst(*Fixture.Graph);
		const bool Required = Mode != ECase::Broadcast && Mode != ECase::OptionalMissingType;
		if (Final)
		{
			auto* Exit = AddNode<UQuestlineNode_Exit>(Graph);
			Exit->OutcomeTag = Solved;
			if (!Wire(First, TEXT("Any Outcome"), Exit, TEXT("Outcome"))) return false;
			AddXP(*Fixture.Graph, Solved, 10);
			if (Mode == ECase::Partial) AddXP(*Fixture.Graph, Solved, 10);
			for (auto& Reward : Fixture.Graph->QuestlineRewards.FindChecked(Solved).Rewards) Reward->bRequiresApplication = Required;
		}
		else
		{
			TArray<UQuestlineNode_Step*> Steps;
			Graph.GetNodesOfClass(Steps);
			auto* Grant = AddNode<UQuestlineNode_Reward>(Graph);
			if (!Wire(First, TEXT("Any Outcome"), Grant, TEXT("Enter")) || !Wire(Grant, TEXT("Forward"), Steps[1], TEXT("Activate"))) return false;
			for (int32 I = 0; I < (Mode == ECase::Partial ? 2 : 1); ++I)
			{
				UXPReward* Reward = Invalid ? NewObject<UQuestUnroutableReward>(Grant) : NewObject<UXPReward>(Grant);
				Reward->RewardGuid = FGuid::NewGuid();
				Reward->bRequiresApplication = Required;
				FindFProperty<FIntProperty>(UXPReward::StaticClass(), TEXT("Amount"))->SetPropertyValue_InContainer(Reward, Mode == ECase::Empty ? 0 : 10);
				Grant->Rewards.Add(Reward);
			}
		}
		FQuestlineGraphCompiler Compiler;
		if (!Compiler.Compile(Fixture.Graph)) return false;
		const FQuestWorld Game;
		auto* Actor = Game.World->SpawnActor<AActor>();
		auto* Other = Game.World->SpawnActor<AActor>();
		const auto Attach = [&](AActor* Owner, bool Apply, FGameplayTag Tag)
		{
			auto* Component = NewObject<UQuestInventoryProbe>(Owner);
			Component->ReactsToRewardTypes.Add(Tag);
			Component->bAppliesRewards = Apply;
			Component->OnRewardGranted.AddDynamic(Component, &UQuestInventoryProbe::Notify);
			Owner->AddInstanceComponent(Component);
			Component->RegisterComponent();
			return Component;
		};
		auto* One = Attach(Actor, Mode != ECase::None && Mode != ECase::Last, XP);
		auto* Hud = Attach(Actor, false, XP.RequestDirectParent());
		auto* Two = Attach(Actor, Mode == ECase::Two || Mode == ECase::Last, XP);
		// T06. A child subscription cannot consume a parent grant the bus will not deliver.
		if (Mode == ECase::Apply || Mode == ECase::None)
		{
			auto* Child = Attach(Actor, true, Subtype);
			Child->ReactsToRewardTypes.FindChecked(Subtype).Routing = ESignalRoutingMode::Ancestors;
		}
		auto* Foreign = Attach(Other, true, XP);
		if (!Actor->HasActorBegunPlay()) Actor->DispatchBeginPlay();
		if (!Other->HasActorBegunPlay()) Other->DispatchBeginPlay();
		One->RejectAt = Mode == ECase::Reject ? 1 : Mode == ECase::Partial ? 2 : 0;
		auto* Manager = Game.Instance->GetSubsystem<UQuestManagerSubsystem>();
		Manager->OnRewardFailed.AddDynamic(One, &UQuestInventoryProbe::Failed);
		if (Mode == ECase::ResetOnFailure)
		{
			One->AfterFailure = [&]
			{
				API::ResetQuestState(Game.World);
				API::StartQuestline(Game.World, Fixture.Graph);
			};
		}
		One->AfterApply = [&]
		{
			FSimpleQuestSaveSnapshot Partial;
			TestEqual(TEXT("During inventory application"), API::TryCaptureWithoutAdvancing(Game.World, Partial), EQuestSnapshotCaptureResult::Busy);
			if (Mode == ECase::ResetAfter) API::ResetQuestState(Game.World);
		};
		API::StartQuestline(Game.World, Fixture.Graph);
		if (!Complete(Game, *Fixture.Graph, TEXT("First"), Solved, Actor)) return false;
		const bool Reset = Mode == ECase::ResetAfter;
		const bool Failure = MissingType || Mode == ECase::None || Mode == ECase::Two || Mode == ECase::Reject || Mode == ECase::Partial;
		const int32 Paid = (!Failure || Mode == ECase::Partial) && !Invalid && Mode != ECase::Empty ? 1 : 0;
		const int32 Notified = Reset ? 0 : Paid;
		TestEqual(TEXT("One committed effect per accepted item"), One->Balance + Two->Balance, Required ? 10 * Paid : 0);
		TestEqual(TEXT("HUD listens via parent"), Hud->Grants, Notified);
		TestEqual(TEXT("Two distinct exact listeners"), One->Grants + Two->Grants, 2 * Notified);
		TestEqual(TEXT("Foreign actor sees nothing"), Foreign->Balance + Foreign->Grants, 0);
		if (Mode == ECase::ResetOnFailure)
			TestTrue(TEXT("Failure handler starts a fresh run, unreachable by the retired reward"), Game.IsActive(*Fixture.Graph, TEXT("First")));
		TestEqual(TEXT("Exactly one explicit failure"), One->Failures.Num(), Failure ? 1 : 0);
		if (Failure && One->Failures.Num()) TestEqual(TEXT("Failure reason"), One->Failures[0],
			MissingType ? EQuestGrantResult::InvalidRewardType :
			Mode == ECase::None ? EQuestGrantResult::MissingHandler : Mode == ECase::Two ? EQuestGrantResult::MultipleHandlers : EQuestGrantResult::Rejected);
		if (Final)
			TestEqual(TEXT("Terminal record remains committed unless reset"), Game.Instance->GetSubsystem<UQuestStateSubsystem>()->GetResolutionCount(Fixture.Graph->GetIdentityTag()), Reset ? 0 : 1);
		else
			TestEqual(TEXT("Required failure stops Forward"), Game.IsActive(*Fixture.Graph, TEXT("Second")), !Failure && !Reset);
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestEffectIsolationTest, "SimpleQuest.Ownership.EffectIsolation", QuestCompilePublicationTests::Flags)
bool FQuestEffectIsolationTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	const FQuestWorld Game;
	TStrongObjectPtr<UQuestCompileNestedReward> Reward(NewObject<UQuestCompileNestedReward>());
	Reward->RewardGuid = FGuid::NewGuid();
	const FGameplayTag Type = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Reward.Experience"));
	const auto AddReceiver = [&](UQuestCompileRewardObserver& Sink) -> AActor*
	{
		auto* Actor = Game.World->SpawnActor<AActor>();
		if (!Actor) return nullptr;
		auto* Component = NewObject<UQuestRewardRecipientComponent>(Actor);
		Sink.ExpectedReward = Reward->RewardGuid;
		Component->ReactsToRewardTypes.Add(Type);
		Component->OnRewardGranted.AddDynamic(&Sink, &UQuestCompileRewardObserver::OnRecipientGrant);
		Actor->AddInstanceComponent(Component);
		Component->RegisterComponent();
		if (!Actor->HasActorBegunPlay()) Actor->DispatchBeginPlay();
		return Actor;
	};
	TStrongObjectPtr<UQuestCompileRewardObserver> First(NewObject<UQuestCompileRewardObserver>());
	TStrongObjectPtr<UQuestCompileRewardObserver> Second(NewObject<UQuestCompileRewardObserver>());
	FQuestRewardActivationContext Outer, Inner;
	Reward->DispatchTryGrantReward(Outer);
	Reward->DispatchTryGrantReward(Inner);
	TestEqual(TEXT("Two unread batches survive before consumption"), Reward->TakePendingGrants().Num(), 2);
	TestTrue(TEXT("Taking consumes grants"), Reward->TakePendingGrants().IsEmpty());
	Outer.Instigator = AddReceiver(*First);
	Inner.Instigator = AddReceiver(*Second);
	if (!Outer.Instigator.IsValid() || !Inner.Instigator.IsValid()) return false;
	auto* Signals = Game.Instance->GetSubsystem<USignalSubsystem>();
	Reward->AfterEmission = [&]
	{
		FSimpleQuestSaveSnapshot Partial;
		TestEqual(TEXT("No partial effect snapshot"), USimpleQuestBlueprintLibrary::TryCaptureWithoutAdvancing(Game.World, Partial),
			EQuestSnapshotCaptureResult::Busy);
		UQuestRewardNode::GrantRewardSet({Reward.Get()}, Inner, Signals);
	};
	UQuestRewardNode::GrantRewardSet({Reward.Get()}, Outer, Signals);
	TestEqual(TEXT("Outer actor received only the outer effect"), First->Amounts, TArray<int32>{7});
	TestEqual(TEXT("Inner actor received only the inner effect"), Second->Amounts, TArray<int32>{7});
	const auto BeforeEcho = First->Grants;
	FQuestRewardContext Echo;
	Echo.RewardGuid = Reward->RewardGuid;
	Echo.RewardType = Type;
	Echo.Recipient = Outer.Instigator;
	Signals->PublishMessage(Type, FQuestRewardGrantedEvent(Echo));
	TestEqual(TEXT("An external publisher notifies a matching recipient once"), First->Grants, BeforeEcho + 1);
	TestEqual(TEXT("A public event cannot apply an effect"), First->Amounts, TArray<int32>{7});
	TestEqual(TEXT("A targeted event does not reach a different recipient"), Second->Grants, 1);
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestTriggerRebuildTest, "SimpleQuest.Ownership.TriggerProjection", QuestCompilePublicationTests::Flags)
bool FQuestTriggerRebuildTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	const FQuestWorld Game;
	FCountingGraph Graph;
	if (!Graph.Build()) return false;
	auto* Trigger = SpawnTrigger(*Game.World, FGameplayTagContainer(Graph.Tag));
	FSimpleQuestSaveSnapshot Empty, Live;
	if (API::TryCaptureWithoutAdvancing(Game.World, Empty) != EQuestSnapshotCaptureResult::Captured || !Graph.Start(Game)) return false;
	TestTrue(TEXT("A normal start installs the handles"), Trigger->IsWatchingActivePlacement(Graph.Tag));
	if (API::TryCaptureWithoutAdvancing(Game.World, Live) != EQuestSnapshotCaptureResult::Captured) return false;
	for (int32 Index = 0; Index < 2; ++Index)
	{
		API::RestoreQuestState(Game.World, Empty);
		TestFalse(TEXT("An old subscription cannot survive replacement"), Trigger->IsWatchingActivePlacement(Graph.Tag));
		API::RestoreQuestState(Game.World, Live);
		TestTrue(TEXT("The trigger tracks the restored placement"), Trigger->IsWatchingActivePlacement(Graph.Tag));
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestMissingOwnerTest, "SimpleQuest.Ownership.MissingOwner", QuestCompilePublicationTests::Flags)
bool FQuestMissingOwnerTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FCountingGraph Graph;
	if (!Graph.Build()) return false;
	const FQuestWorld Game;
	if (!Graph.Start(Game)) return false;
	FSimpleQuestSaveSnapshot Saved, Probe;
	if (API::TryCaptureWithoutAdvancing(Game.World, Saved) != EQuestSnapshotCaptureResult::Captured) return false;
	if (!TestEqual(TEXT("Saved active work"), Saved.RequiredPlacements.Num(), 1)) return false;
	Saved.RequiredPlacements.Reset();
	Saved.RequiredSteps.Reset();
	Saved.ObjectiveStates.Reset();
	API::RestoreQuestState(Game.World, Saved);
	TestTrue(TEXT("Live facts without any responsible placement block capture"),
		API::TryCaptureWithoutAdvancing(Game.World, Probe) != EQuestSnapshotCaptureResult::Captured);
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestForeignHoldTest, "SimpleQuest.Ownership.HoldAuthority", QuestCompilePublicationTests::Flags)
bool FQuestForeignHoldTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FCountingGraph Graph;
	if (!Graph.Build()) return false;
	const FQuestWorld First, Second;
	const auto Mine = API::HoldQuestAdvancement(First.World, Graph.Tag, TEXT("First"), true);
	const auto Theirs = API::HoldQuestAdvancement(Second.World, Graph.Tag, TEXT("Second"), true);
	if (!Mine.IsValid() || !Theirs.IsValid()) return false;
	auto* Other = Second.Instance->GetSubsystem<UQuestManagerSubsystem>();
	API::ReleaseQuestAdvancement(Second.World, Mine);
	TestTrue(TEXT("A hold belongs to the issuing game"), Other->HasOutstandingAdvancement());
	API::ReleaseQuestAdvancement(First.World, Mine);
	API::ReleaseQuestAdvancement(Second.World, Theirs);
	TestFalse(TEXT("Each owner can release its own hold"), Other->HasOutstandingAdvancement());
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestRevocationDirectTest, "SimpleQuest.Ownership.DirectCommandsInCleanup", QuestCompilePublicationTests::Flags)
bool FQuestRevocationDirectTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FCountingGraph A, B;
	if (!A.Build(UQuestEditingObjectiveProbe::StaticClass()) || !B.Build()) return false;
	const FQuestWorld Game;
	auto* Objective = Cast<UQuestEditingObjectiveProbe>(A.Start(Game));
	auto* Other = B.Start(Game);
	if (!Objective || !Other) return false;
	bool Cleanup = false;
	Objective->OnInterruptedDeactivation = [&]
	{
		Cleanup = true;
		API::EndQuestlineRun(Game.World, B.Source.Graph);
		const auto Hold = API::HoldQuestAdvancement(Game.World, B.Tag, TEXT("Retired"), true);
		TestFalse(TEXT("Retired objective cannot allocate new work"), Hold.IsValid());
	};
	API::DeactivateQuest(Game.World, A.Tag);
	TestTrue(TEXT("Ran cleanup"), Cleanup);
	TestTrue(TEXT("Retirement cannot terminate another run"), B.Get(Game) == Other);
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestCompositeExtension, "SimpleQuest.Ownership.CompositeObjective", QuestCompilePublicationTests::Flags)
bool FQuestCompositeExtension::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using FProbe = UQuestEditingObjectiveProbe;
	const auto Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	for (bool All : {true,false})
	for (bool Reverse : {true,false})
	{
		FCountingGraph Graph;
		const FQuestWorld Game;
		if (!Graph.Build(FProbe::StaticClass())) return false;
		auto* Root = Cast<FProbe>(Graph.Start(Game));
		if (!Root) return false;
		int32 Parts = 0, Finishes = 0;
		Root->OnPart = [&]
		{
			if (++Parts == (All ? 2 : 1))
			{
				++Finishes;
				Root->SetCurrentElements(2);
				Root->CompleteByAddingProgress(Solved);
			}
		};
		const auto CreatePart = [&]()
		{
			auto* Part = NewObject<FProbe>(Root);
			FQuestObjectiveAuthoredConfig Config;
			Config.NumElementsRequired = 3;
			Part->DispatchOnObjectiveActivated(Config, {}, Graph.Tag);
			Part->OnQuestObjectiveComplete.AddDynamic(Root, &FProbe::PartFinished);
			Part->SetCurrentElements(2);
			auto Saved = Part->CaptureObjectiveState();
			Part->SetCurrentElements(0);
			Part->RestoreObjectiveState(Saved);
			TestEqual(TEXT("A live child can independently restore"), Part->GetCurrentElements(), 2);
			Part->OnTriggered = [=] { Part->CompleteByAddingProgress(Solved); };
			TestEqual(TEXT("Live child owns its progress"), Part->GetCurrentElements(), 2);
			return Part;
		};
		auto* A = CreatePart();
		auto* B = CreatePart();
		if (Reverse) Swap(A,B);
		A->DispatchTryCompleteObjective({});
		TestEqual(TEXT("Child receives its own trigger"), A->Triggers, 1);
		TestEqual(TEXT("Parent decides when it is done"), Finishes, All ? 0 : 1);
		B->DispatchTryCompleteObjective({});
		TestEqual(TEXT("Only live children finish"), Parts, All ? 2 : 1);
		TestEqual(TEXT("Parent resolves exactly once"), Finishes, 1);
	}
	// A composite can forward interruption itself or leave it to the framework.
	for (bool Forward : {true, false})
	{
		FCountingGraph Graph;
		const FQuestWorld Game;
		if (!Graph.Build(FProbe::StaticClass())) return false;
		auto* Root = Cast<FProbe>(Graph.Start(Game));
		if (!Root) return false;
		TStrongObjectPtr<FProbe> Child(NewObject<FProbe>(Root));
		Child->DispatchOnObjectiveActivated({}, {}, Graph.Tag);
		TStrongObjectPtr<FProbe> Leaf(NewObject<FProbe>(Child.Get()));
		Leaf->DispatchOnObjectiveActivated({}, {}, Graph.Tag);
		const TWeakObjectPtr<FProbe> WeakLeaf(Leaf.Get());
		auto* Target = Game.World->SpawnActor<AActor>();
		if (!Target) return false;
		Target->SetActorHiddenInGame(true);
		TStrongObjectPtr<FProbe> Effect(NewObject<FProbe>());
		Effect->ApplyTarget = [](UObject* Object, bool Enabled) { CastChecked<AActor>(Object)->SetActorHiddenInGame(!Enabled); };
		Game.Instance->GetSubsystem<UQuestStateSubsystem>()->OnQuestTargetVisibility.AddDynamic(Effect.Get(), &FProbe::RecordTarget);
		Leaf->SetTarget(Target, true);
		TestFalse(TEXT("Grandchild acquired the visible target"), Target->IsHidden());
		int32 LeafStops = 0;
		Leaf->OnInterruptedDeactivation = [&] { ++LeafStops; };
		TStrongObjectPtr<FProbe> Publisher(NewObject<FProbe>());
		Publisher->OnEnableTarget.AddDynamic(Child.Get(), &FProbe::RecordTarget);
		Publisher->SetTarget(Game.World, true);
		Child->OnInterruptedDeactivation = [&]
		{
			Publisher->OnEnableTarget.RemoveDynamic(Child.Get(), &FProbe::RecordTarget);
			Child->DispatchOnObjectiveDeactivated(EQuestObjectiveDeactivationReason::Interrupted);
			TestTrue(TEXT("Re-entry preserves the cleanup context"), Child->GetOwningStepTag() == Graph.Tag &&
				Child->GetDeactivationReason() == EQuestObjectiveDeactivationReason::Interrupted);
		};
		Root->OnEnableTarget.AddDynamic(Root, &FProbe::RecordTarget);
		Root->OnInterruptedDeactivation = [&]
		{
			Child->DispatchTryCompleteObjective({});
			// The extension owns the only reference to a grandchild. It can drop it during cleanup.
			Leaf.Reset();
			CollectGarbage(RF_NoFlags);
			if (Forward) Child->DispatchOnObjectiveDeactivated(Root->GetDeactivationReason());
			Root->SetTarget(Game.World, false);
		};
		USimpleQuestBlueprintLibrary::DeactivateQuest(Game.World, Graph.Tag);
		Publisher->SetTarget(Game.World, true);
		Root->SetTarget(Game.World, false);
		TestEqual(TEXT("Grandchild survives until its own cleanup"), LeafStops, 1);
		TestTrue(TEXT("Grandchild interrupted exactly once"), WeakLeaf.IsValid() &&
			WeakLeaf->Interruptions == 1 && WeakLeaf->CompletionHooks == 0);
		TestTrue(TEXT("Grandchild released the actor"), Target->IsHidden());
		TestEqual(TEXT("One actual visibility pair"), Effect->TargetTransitions, TArray<bool>{true, false});
		TestEqual(TEXT("Child stops once"), Child->Interruptions, 1);
		TestEqual(TEXT("Child unsubscribed from the publisher"), Child->TargetTransitions, TArray<bool>{true});
		TestEqual(TEXT("Gameplay already revoked during parent cleanup"), Child->Triggers, 0);
		TestEqual(TEXT("Explicit local disable only during cleanup"), Root->TargetTransitions, TArray<bool>{false});
		CollectGarbage(RF_NoFlags);
		TestFalse(TEXT("The cleanup does not retain parts"), WeakLeaf.IsValid());
	}
	// The child completes first. Its cleanup may overlap its parent's or be forwarded later.
	using EReason = EQuestObjectiveDeactivationReason;
	enum class EOrder { InsideChild, Forwarded, Automatic };
	for (const EOrder Order : {EOrder::InsideChild, EOrder::Forwarded, EOrder::Automatic})
	{
		FCountingGraph Graph;
		const FQuestWorld Game;
		if (!Graph.Build(FProbe::StaticClass())) return false;
		auto* Root = Cast<FProbe>(Graph.Start(Game));
		if (!Root) return false;
		TStrongObjectPtr<FProbe> Child(NewObject<FProbe>(Root));
		FQuestObjectiveAuthoredConfig One;
		One.NumElementsRequired = 1;
		Child->DispatchOnObjectiveActivated(One, {}, Graph.Tag);
		TStrongObjectPtr<FProbe> Leaf(NewObject<FProbe>(Child.Get()));
		Leaf->DispatchOnObjectiveActivated({}, {}, Graph.Tag);
		TStrongObjectPtr<FProbe> Sibling(NewObject<FProbe>(Root));
		Sibling->DispatchOnObjectiveActivated(One, {}, Graph.Tag);
		Child->OnCompletedDeactivation = [&]
		{
			if (Order == EOrder::InsideChild)
			{
				Root->SetCurrentElements(2);
				Root->CompleteByAddingProgress(Solved);
				TestTrue(TEXT("Nested completion retired the tree before forwarding"),
					Root->CompletionHooks == 1 && Root->IsReleased() && Child->IsReleased() && Leaf->IsReleased());
			}
			Leaf->DispatchOnObjectiveDeactivated(Child->GetDeactivationReason());
		};
		Root->OnCompletedDeactivation = [&] { USimpleQuestBlueprintLibrary::EndQuestlineRun(Game.World, Graph.Source.Graph); };
		if (Order == EOrder::Forwarded)
			Root->OnInterruptedDeactivation = [&] { Child->DispatchOnObjectiveDeactivated(EReason::Completed); };
		Child->CompleteByAddingProgress(Solved);
		if (!TestTrue(TEXT("The part committed its result first"), Child->HasCompleted())) return false;
		if (Order == EOrder::InsideChild) Child->DispatchOnObjectiveDeactivated(EReason::Completed);
		else USimpleQuestBlueprintLibrary::DeactivateQuest(Game.World, Graph.Tag);
		TestEqual(TEXT("Parent cleanup preserves a completed part's reason"), Child->CompletionHooks, 1);
		TestEqual(TEXT("A nested stop preserves the pending handoff to the leaf"), Leaf->CompletionHooks, 1);
		TestEqual(TEXT("Only parent interruption stops the unfinished sibling"), Sibling->Interruptions, Order == EOrder::InsideChild ? 0 : 1);
		TestEqual(TEXT("No fabricated sibling completion"), Sibling->CompletionHooks, 0);
		TestEqual(TEXT("No spurious interruption"), Child->Interruptions + Leaf->Interruptions, 0);
	}
	// A delayed reply may keep a child alive across a replacement and GC.
	for (bool Restore : {false, true})
	{
		FCountingGraph Graph;
		const FQuestWorld Game;
		if (!Graph.Build(FProbe::StaticClass())) return false;
		auto* Root = Graph.Start(Game);
		if (!Root) return false;
		const auto Snapshot = USimpleQuestBlueprintLibrary::CaptureQuestState(Game.World);
		TStrongObjectPtr<FProbe> Child(NewObject<FProbe>(Root));
		FQuestObjectiveAuthoredConfig Config;
		Config.NumElementsRequired = 3;
		Child->DispatchOnObjectiveActivated(Config, {}, Graph.Tag);
		Child->SetCurrentElements(2);
		Child->OnEnableTarget.AddDynamic(Child.Get(), &FProbe::RecordTarget);
		Child->SetTarget(Game.World, true);
		Child->OnTriggered = [&]
		{
			if (Restore)
			{
				TestTrue(TEXT("Nested restore accepted"), USimpleQuestBlueprintLibrary::TryApplyQuestSnapshot(Game.World, Snapshot));
				USimpleQuestBlueprintLibrary::RestoreQuestGraphs(Game.World);
				FString Failure;
				TestFalse(TEXT("Replacement waits for the old callback to unwind"),
					USimpleQuestBlueprintLibrary::IsQuestRestoreComplete(Game.World, Failure));
			}
			else
			{
				USimpleQuestBlueprintLibrary::ResetQuestState(Game.World);
				Graph.Start(Game);
			}
			Child->CompleteByAddingProgress(Solved);
		};
		Child->DispatchTryCompleteObjective({});
		FString Failure;
		if (Restore) TestTrue(TEXT("Ready after unwind"), USimpleQuestBlueprintLibrary::IsQuestRestoreComplete(Game.World, Failure));
		CollectGarbage(RF_NoFlags);
		Child->DispatchTryCompleteObjective({});
		Child->SetTarget(Game.World, true);
		TestEqual(TEXT("Cancelled child only releases its target"), Child->TargetTransitions, TArray<bool>{true, false});
		TestTrue(TEXT("Late child cannot progress"), Child->Triggers == 1 && Child->GetCurrentElements() == 2);
		auto* NewRoot = Cast<FProbe>(Graph.Get(Game));
		if (!TestTrue(TEXT("Replacement retained"), NewRoot && NewRoot != Root && !NewRoot->HasCompleted())) return false;
		NewRoot->DispatchTryCompleteObjective({});
		TestEqual(TEXT("Replacement still receives input"), NewRoot->Triggers, 1);
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestExtensionRegistration, "SimpleQuest.Ownership.MixedRegistration", QuestCompilePublicationTests::Flags)
bool FQuestExtensionRegistration::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	for (bool ExternalFirst : {true, false})
	{
		const FQuestWorld Game;
		FCountingGraph Graph;
		if (!Graph.Build()) return false;
		auto* State = Game.Instance->GetSubsystem<UQuestStateSubsystem>();
		auto* External = NewObject<UCountingQuestObjective>(Game.World->SpawnActor<AActor>());
		if (ExternalFirst) State->RegisterActiveObjective(External,{Graph.Tag});
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Graph.Source.Graph);
		auto* Live = State->GetObjectiveAtPlacement(Graph.Tag);
		if (!Live) return false;
		if (!ExternalFirst) State->RegisterActiveObjective(External,{Graph.Tag});
		TestTrue(TEXT("Public lookup follows registration order"), Graph.Get(Game) == (ExternalFirst ? Live : External));
		State->UnregisterActiveObjective(External);
		TestTrue(TEXT("Removal never revives displaced registrations"), Graph.Get(Game) == (ExternalFirst ? Live : nullptr));
		TestTrue(TEXT("Step retains its exact activation"), State->GetObjectiveAtPlacement(Graph.Tag) == Live);
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestTargetLeaseTest, "SimpleQuest.Ownership.TargetLifetime", QuestCompilePublicationTests::Flags)
bool FQuestTargetLeaseTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	{
		const FQuestWorld Game;
		auto* Target = Game.World->SpawnActor<AActor>();
		auto* Owner = NewObject<UQuestEditingObjectiveProbe>(Target);
		auto* Early = NewObject<UQuestEditingObjectiveProbe>(Target);
		auto* Late = NewObject<UQuestEditingObjectiveProbe>(Target);
		Owner->OnEnableTarget.AddDynamic(Early, &UQuestEditingObjectiveProbe::RecordTarget);
		Owner->SetTarget(Target, true);
		Owner->OnEnableTarget.RemoveDynamic(Early, &UQuestEditingObjectiveProbe::RecordTarget);
		Owner->OnEnableTarget.AddDynamic(Late, &UQuestEditingObjectiveProbe::RecordTarget);
		Owner->SetTarget(Target, false);
		TestEqual(TEXT("Removed handler stays removed"), Early->TargetTransitions, TArray<bool>{true});
		TestEqual(TEXT("Replacement receives release"), Late->TargetTransitions, TArray<bool>{false});
	}
	// T05. The original self-bound observer can expire before the last owner releases.
	for (bool WithHUD : {false, true})
	{
		const FQuestWorld Game;
		auto* Target = Game.World->SpawnActor<AActor>();
		TStrongObjectPtr<UQuestEditingObjectiveProbe> First(NewObject<UQuestEditingObjectiveProbe>(Target));
		TStrongObjectPtr<UQuestEditingObjectiveProbe> Last(NewObject<UQuestEditingObjectiveProbe>(Target));
		TStrongObjectPtr<UQuestEditingObjectiveProbe> HUD(NewObject<UQuestEditingObjectiveProbe>());
		auto* State = Game.Instance->GetSubsystem<UQuestStateSubsystem>();
		Target->SetActorHiddenInGame(true);
		TStrongObjectPtr<UQuestEditingObjectiveProbe> Effect(NewObject<UQuestEditingObjectiveProbe>());
		Effect->ApplyTarget = [](UObject* Object, bool Enabled) { CastChecked<AActor>(Object)->SetActorHiddenInGame(!Enabled); };
		State->OnQuestTargetVisibility.AddDynamic(Effect.Get(), &UQuestEditingObjectiveProbe::RecordTarget);
		if (WithHUD) State->OnQuestTargetVisibility.AddDynamic(HUD.Get(), &UQuestEditingObjectiveProbe::RecordTarget);
		for (auto* Owner : {First.Get(), Last.Get()})
		{
			Owner->OnEnableTarget.AddDynamic(Owner, &UQuestEditingObjectiveProbe::RecordTarget);
			Owner->SetTarget(Target, true);
		}
		First->SetTarget(Target, false);
		TestEqual(TEXT("One initial enable"), Effect->TargetTransitions, TArray<bool>{true});
		TestEqual(TEXT("First receives local pair"), First->TargetTransitions, TArray<bool>{true, false});
		TestEqual(TEXT("Second receives its own enable"), Last->TargetTransitions, TArray<bool>{true});
		TWeakObjectPtr<UQuestEditingObjectiveProbe> Released(First.Get());
		First.Reset();
		CollectGarbage(RF_NoFlags);
		TestFalse(TEXT("A lease cannot retain a retired owner"), Released.IsValid());
		TestFalse(TEXT("The shared actor remains visible across GC"), Target->IsHidden());
		Last->SetTarget(Target, false);
		TestTrue(TEXT("The last release hides the actor even with an independent observer"), Target->IsHidden());
		if (WithHUD) TestEqual(TEXT("Observer receives exactly one pair"), HUD->TargetTransitions, TArray<bool>{true, false});
		TestEqual(TEXT("Live owner disables after original observer expires"), Last->TargetTransitions, TArray<bool>{true,false});
		TestEqual(TEXT("One physical pair across GC"), Effect->TargetTransitions, TArray<bool>{true,false});
		Effect->OnTargetReleased = [&] { Last->SetTarget(Target,true); };
		Last->SetTarget(Target,true);
		Last->SetTarget(Target,false);
		TestFalse(TEXT("Reacquisition in release wins"), Target->IsHidden());
		Last->SetTarget(Target,false);
		TestTrue(TEXT("Reacquired owner releases"), Target->IsHidden());
	}
	enum class EClaims { Single, SharedObserver, DistinctObservers, SilentFirst, SilentLast };
	for (const auto Claims : {EClaims::Single, EClaims::SharedObserver, EClaims::DistinctObservers, EClaims::SilentFirst, EClaims::SilentLast})
	for (bool ByClass : {false, true})
	for (bool Reverse : {false, true})
	{
		FCountingGraph A, B;
		if (!A.Build(UQuestEditingObjectiveProbe::StaticClass()) || !B.Build(UQuestEditingObjectiveProbe::StaticClass())) return false;
		const FQuestWorld Game;
		UObject* Target = ByClass ? static_cast<UObject*>(AActor::StaticClass()) : Game.World->SpawnActor<AActor>();
		const bool Shared = Claims != EClaims::Single;
		TStrongObjectPtr<UQuestEditingObjectiveProbe> Sink(NewObject<UQuestEditingObjectiveProbe>());
		TStrongObjectPtr<UQuestEditingObjectiveProbe> Peer(NewObject<UQuestEditingObjectiveProbe>());
		TStrongObjectPtr<UQuestEditingObjectiveProbe> Effect(NewObject<UQuestEditingObjectiveProbe>());
		Game.Instance->GetSubsystem<UQuestStateSubsystem>()->OnQuestTargetVisibility.AddDynamic(
			Effect.Get(), &UQuestEditingObjectiveProbe::RecordTarget);
		const auto Begin = [&](FCountingGraph& Graph)
		{
			auto* Owner = Cast<UQuestEditingObjectiveProbe>(Graph.Start(Game));
			if (Owner)
			{
				auto* Observer = Claims == EClaims::DistinctObservers && &Graph == &B ? Peer.Get() : Sink.Get();
				const bool Silent = (Claims == EClaims::SilentFirst && &Graph == &A) || (Claims == EClaims::SilentLast && &Graph == &B);
				if (!Silent) Owner->OnEnableTarget.AddDynamic(Observer, &UQuestEditingObjectiveProbe::RecordTarget);
				if (!Silent) Owner->OnInterruptedDeactivation = [=] { Owner->SetTarget(Target, false); };
				Owner->SetTarget(Target, true);
			}
			return Owner;
		};
		auto* First = Begin(A);
		auto* Other = Shared ? Begin(B) : nullptr;
		if (!First || !Target || (Shared && !Other)) return false;
		TestEqual(TEXT("One physical enable"), Effect->TargetTransitions, TArray<bool>{true});
		const bool OtherFirst = Shared && Reverse;
		API::DeactivateQuest(Game.World, OtherFirst ? B.Tag : A.Tag);
		auto* Retired = OtherFirst ? Other : First;
		TestEqual(TEXT("One interrupt"), Retired->Interruptions, 1);
		Retired->SetTarget(Target, false);
		Retired->SetTarget(Target, true);
		if (Shared)
		{
			TestEqual(TEXT("A surviving owner keeps its highlight"), Effect->TargetTransitions, TArray<bool>{true});
			API::DeactivateQuest(Game.World, OtherFirst ? A.Tag : B.Tag);
		}
		TestTrue(TEXT("Actual target, including classes"), Sink->LastTarget == Target);
		TestEqual(TEXT("Exactly one disable on final teardown"), Effect->TargetTransitions, TArray<bool>{true, false});
		TestEqual(TEXT("Every local registration receives its pair"), Sink->TargetTransitions,
			Claims == EClaims::SharedObserver ? TArray<bool>{true,true,false,false} : TArray<bool>{true,false});
		TestEqual(TEXT("Distinct listeners receive independent pairs"), Peer->TargetTransitions,
			Claims == EClaims::DistinctObservers ? TArray<bool>{true,false} : TArray<bool>{});
	}
	// An author can replace the run from a completion hook. Both runs drive the same HUD.
	for (bool InterruptPart : {false, true})
	{
		FCountingGraph Graph;
		const FQuestWorld Game;
		using FProbe = UQuestEditingObjectiveProbe;
		if (!Graph.Build(FProbe::StaticClass())) return false;
		TStrongObjectPtr<FProbe> Old(Cast<FProbe>(Graph.Start(Game)));
		TStrongObjectPtr<FProbe> HUD(NewObject<FProbe>());
		if (!Old) return false;
		TStrongObjectPtr<FProbe> Child(NewObject<FProbe>(Old.Get()));
		Child->DispatchOnObjectiveActivated({}, {}, Graph.Tag);
		int32 ChildStops = 0;
		Child->OnEnableTarget.AddDynamic(HUD.Get(), &FProbe::RecordTarget);
		const auto StopPart = [&]
		{
			++ChildStops;
			Child->SetTarget(Game.World, false);
			Child->DispatchTryCompleteObjective({});
			API::DeactivateQuest(Game.World, Graph.Tag);
		};
		Child->OnCompletedDeactivation = StopPart;
		Child->OnInterruptedDeactivation = StopPart;
		Old->OnEnableTarget.AddDynamic(HUD.Get(), &FProbe::RecordTarget);
		Old->SetTarget(Game.World, true);
		Old->OnCompletedDeactivation = [&]
		{
			API::ResetQuestState(Game.World);
			auto* Current = Cast<FProbe>(Graph.Start(Game));
			if (!TestTrue(TEXT("Replaced during completion"), Current && Current != Old.Get() && Old->IsReleased())) return;
			Current->OnEnableTarget.AddDynamic(HUD.Get(), &FProbe::RecordTarget);
			Current->SetTarget(Game.World, true);
			Child->DispatchOnObjectiveDeactivated(InterruptPart ?
				EQuestObjectiveDeactivationReason::Interrupted : Old->GetDeactivationReason());
			TestTrue(TEXT("Retired child cannot end the replacement"), Graph.Get(Game) == Current);
			TestEqual(TEXT("Retired child cannot consume a trigger"), Child->Triggers, 0);
			Old->SetTarget(Game.World, false);
		};
		Old->SetCurrentElements(2);
		Old->CompleteByAddingProgress(FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved")));
		TestEqual(TEXT("Forwarded reason is preserved exactly once"), Child->CompletionHooks, InterruptPart ? 0 : 1);
		TestEqual(TEXT("Only an explicit interruption cancels the part"), Child->Interruptions, InterruptPart ? 1 : 0);
		TestEqual(TEXT("Parent can finish forwarding cleanup after replacement"), ChildStops, 1);
		TestEqual(TEXT("Old callback cannot hide the replacement"), HUD->TargetTransitions, TArray<bool>{true, false, true});
	}
	// Completing a step keeps its objective alive until the end of the frame.
	FCountingGraph Replay;
	SetReplay(*Replay.Source.Graph, true);
	if (!Replay.Build(UQuestEditingObjectiveProbe::StaticClass())) return false;
	const FQuestWorld Game;
	auto* Manager = Game.Instance->GetSubsystem<UQuestManagerSubsystem>();
	TStrongObjectPtr<UQuestEditingStartObserver> Observer(NewObject<UQuestEditingStartObserver>());
	Game.Instance->GetSubsystem<USignalSubsystem>()->SubscribeMessage(Replay.Tag, Observer.Get(),
		&UQuestEditingStartObserver::Observe, FSignalRoutingDefaults::ExactOnly);
	auto* First = Cast<UQuestEditingObjectiveProbe>(Replay.Start(Game));
	if (!First) return false;
	TStrongObjectPtr<UQuestEditingObjectiveProbe> Listener(NewObject<UQuestEditingObjectiveProbe>());
	First->OnEnableTarget.AddDynamic(Listener.Get(), &UQuestEditingObjectiveProbe::RecordTarget);
	First->SetTarget(Game.World, true);
	bool Cancelled = false;
	Listener->OnTargetReleased = [&] { Cancelled = Manager->SubmitReply(Observer->LastStarted.Cancellation); };
	First->SetCurrentElements(2);
	if (!First->CompleteByAddingProgress(FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved")))) return false;
	const auto Before = UQuestEditingObjectiveProbe::Activations;
	API::ActivateQuest(Game.World, Replay.Tag, {}, false);
	Listener->OnTargetReleased = nullptr;
	TestEqual(TEXT("A second start was issued in the same frame"), Observer->Starts, 2);
	TestTrue(TEXT("Accepted the new activation's own cancellation"), Cancelled);
	TestEqual(TEXT("Release callback ran for the actual target"), Listener->TargetTransitions, TArray<bool>{true, false});
	TestEqual(TEXT("Cancelled activation does not invoke author code"), UQuestEditingObjectiveProbe::Activations, Before);
	TestFalse(TEXT("No live fact after cancellation"), API::IsQuestLive(Game.World, Replay.Tag));
	TestNull(TEXT("No objective after accepted cancellation"), Replay.Get(Game));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestRuleCycleTest, "SimpleQuest.Ownership.RuleCycle", QuestCompilePublicationTests::Flags)
bool FQuestRuleCycleTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	FCountingGraph A, B;
	if (!A.Build() || !B.Build()) return false;
	FGameplayTag Left, Right, External;
	const FString Prefix = TEXT("SimpleQuest.Automation.") + UniqueName();
	const FScopedFixtureGameplayTags Tags(TEXT("SimpleQuest"), TEXT("SimpleQuest"),
		{{Left, *(Prefix + TEXT(".Left"))}, {Right, *(Prefix + TEXT(".Right"))}, {External, *(Prefix + TEXT(".Input"))}});
	// Simulate independently cooked definitions. Neither asset alone contains a cycle.
	auto Install = [](UQuestlineGraph& Definition, FGameplayTag Output, FGameplayTag Input)
	{
		auto* Rule = NewObject<UQuestPrereqRuleNode>(&Definition);
		*FindFProperty<FStructProperty>(Rule->GetClass(), TEXT("GroupTag"))->ContainerPtrToValuePtr<FGameplayTag>(Rule) = Output;
		auto& Expression = *FindFProperty<FStructProperty>(Rule->GetClass(), TEXT("Expression"))->ContainerPtrToValuePtr<FPrerequisiteExpression>(Rule);
		Expression.RootIndex = Expression.AddFactLeaf(Input);
		using FNodes = TMap<FName, TObjectPtr<UQuestNodeBase>>;
		auto* Nodes = FindFProperty<FMapProperty>(Definition.GetClass(), TEXT("CompiledNodes"))->ContainerPtrToValuePtr<FNodes>(&Definition);
		Nodes->Add(Output.GetTagName(), Rule);
	};
	Install(*A.Source.Graph, Left, Right);
	Install(*B.Source.Graph, Right, Left);
	const FQuestWorld Game;
	if (!TestNotNull(TEXT("First dependency is acyclic"), A.Start(Game))) return false;
	TestNull(TEXT("A cross-root cycle is rejected before its first live step"), B.Start(Game));
	TestNotNull(TEXT("A rejected graph leaves the first root live"), A.Get(Game));
	Install(*B.Source.Graph, Right, External);
	const FQuestWorld Fresh;
	if (!A.Start(Fresh) || !B.Start(Fresh)) return false;
	auto* Facts = Fresh.Instance->GetSubsystem<UWorldStateSubsystem>();
	Facts->AddFact(External);
	TestTrue(TEXT("Acyclic rules still propagate"), Facts->HasFact(Left));
	Facts->RemoveFact(External);
	TestFalse(TEXT("Removing an input withdraws the derived fact"), Facts->HasFact(Left));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestOwnerAccessTest, "SimpleQuest.Ownership.Access", QuestCompilePublicationTests::Flags)
bool FQuestOwnerAccessTest::RunTest(const FString&)
{
	using namespace QuestBoundaryProbes;
	// Original SimpleQuest permits these C++ expressions. Verify the actual ownership
	// boundary below instead of relying on the access specifier for enforcement.
	TestTrue(TEXT("The extension API supports activation"), CanActivate<UQuestNodeBase> && CanActivate<UQuestStep>);
	TestTrue(TEXT("Public completion notifications remain available"), CanInjectOutcome<UQuestObjective>);
	TestTrue(TEXT("A caller can release its objective"), CanInterrupt<UQuestObjective>);
	TestTrue(TEXT("Runtime input remains writable by trusted extensions"), CanRewriteActivation<UQuestStep>);
	TestFalse(TEXT("Registry writes are private"), CanReplace<UQuestStateSubsystem>);
	TestFalse(TEXT("Holds are private"), CanReplaceHolds<UQuestManagerSubsystem>);

	using namespace QuestCompilePublicationTests;
	FCountingGraph Graph;
	if (!Graph.Build()) return false;
	const FQuestWorld Game;
	auto* Objective = Graph.Start(Game);
	if (!TestNotNull(TEXT("Control objective"), Objective)) return false;
	auto* State = Game.Instance->GetSubsystem<UQuestStateSubsystem>();
	const auto Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	// A native Objective extension can publish through either upstream API. Both routes
	// must reach the step exactly once, and neither can address the next run.
	using API = USimpleQuestBlueprintLibrary;
	FCountingGraph Native;
	SetReplay(*Native.Source.Graph, true);
	if (!Native.Build(UQuestEditingObjectiveProbe::StaticClass())) return false;
	TStrongObjectPtr<UQuestObjective> Old(Native.Start(Game));
	if (!TestNotNull(TEXT("First activation"), Old.Get())) return false;
	API::EndQuestlineRun(Game.World, Native.Source.Graph);
	auto* Current = Cast<UQuestEditingObjectiveProbe>(Native.Start(Game));
	if (!TestTrue(TEXT("Replay has a new objective"), Current && Current != Old.Get())) return false;
	auto* Step = CastChecked<UQuestStep>(Current->GetOuter());
	TStrongObjectPtr<UQuestEditingProgressObserver> Observer(NewObject<UQuestEditingProgressObserver>());
	Observer->Watch(*Current);
	Step->OnNodeProgress.BindDynamic(Observer.Get(), &UQuestEditingProgressObserver::OnStepProgress);
	Step->OnNodeRefused.BindDynamic(Observer.Get(), &UQuestEditingProgressObserver::OnStepRefused);
	Step->OnNodeTriggerDeactivation.BindDynamic(Observer.Get(), &UQuestEditingProgressObserver::OnStepDeactivated);
	Step->OnNodeTriggerSatisfied.BindDynamic(Observer.Get(), &UQuestEditingProgressObserver::OnStepSatisfied);
	Game.Instance->GetSubsystem<USignalSubsystem>()->SubscribeMessage(Native.Tag, Observer.Get(), &UQuestEditingProgressObserver::Observe);
	const auto Publish = [&](UQuestObjective& Sender)
	{
		Sender.OnQuestObjectiveProgress.Broadcast({});
		Sender.OnQuestObjectiveRefused.Broadcast(Solved, {});
		Sender.OnQuestObjectiveTriggerDeactivation.Broadcast(Solved, {});
		Sender.OnQuestObjectiveTriggerSatisfied.Broadcast({});
	};
	const auto CheckDelivery = [&](int32 Expected)
	{
		TestEqual(TEXT("Step progress"), Observer->StepProgress, Expected);
		TestEqual(TEXT("Progress on the public quest channel"), Observer->Reports, Expected);
		TestEqual(TEXT("Step refusal"), Observer->StepRefusal, Expected);
		TestEqual(TEXT("Step deactivation"), Observer->StepDeactivation, Expected);
		TestEqual(TEXT("Step satisfaction"), Observer->StepSatisfaction, Expected);
		TestEqual(TEXT("Local progress"), Observer->DirectProgress, Expected);
		TestEqual(TEXT("Local refusal"), Observer->Refusals, Expected);
		TestEqual(TEXT("Local deactivation"), Observer->Deactivations, Expected);
		TestEqual(TEXT("Local satisfaction"), Observer->Satisfied, Expected);
	};
	Publish(*Old.Get());
	Old->OnQuestObjectiveComplete.Broadcast(Solved, NAME_None);
	CheckDelivery(0);
	TestTrue(TEXT("Retired broadcasts cannot complete a replacement"),
		Native.Get(Game) == Current && State->GetResolutionCount(Native.Tag) == 0);
	Current->PublishObservations(Solved);
	CheckDelivery(1);
	Publish(*Current);
	CheckDelivery(2);
	Current->OnQuestObjectiveComplete.Broadcast(Solved, NAME_None);
	TestEqual(TEXT("A direct upstream completion reaches the manager"), State->GetResolutionCount(Native.Tag), 1);
	Current->OnQuestObjectiveComplete.Broadcast(Solved, NAME_None);
	TestEqual(TEXT("Repeating the broadcast cannot resolve twice"), State->GetResolutionCount(Native.Tag), 1);
	TestEqual(TEXT("Only one completion hook"), Current->CompletionHooks, 1);
	// Observers are optional. The normal helper must still work after public bindings are removed.
	Objective->OnQuestObjectiveComplete.Clear();
	CastChecked<UQuestStep>(Objective->GetOuter())->OnNodeCompleted.Unbind();
	if (!CompleteInstance(Objective, Solved)) return false;
	TestEqual(TEXT("Extension bindings cannot displace the real completion"), State->GetResolutionCount(Graph.Tag), 1);

	FCountingGraph Legacy;
	if (!Legacy.Build()) return false;
	auto* Started = Legacy.Start(Game);
	if (!TestNotNull(TEXT("Second native step"), Started)) return false;
	auto* Emitter = CastChecked<UQuestStep>(Started->GetOuter());
	Emitter->OnNodeCompleted.ExecuteIfBound(Emitter, Solved, Solved.GetTagName());
	TestEqual(TEXT("The original native node output still reaches the manager"), State->GetResolutionCount(Legacy.Tag), 1);
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestWholeMapTest, "SimpleQuest.Ownership.BulkRestore", QuestCompilePublicationTests::Flags)
bool FQuestWholeMapTest::RunTest(const FString&)
{
    using namespace QuestCompilePublicationTests;
    using API = USimpleQuestBlueprintLibrary;
    FCountingGraph Graph;
    if (!Graph.Build()) return false;
    const FQuestWorld Game;
    auto* World = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
    auto* Bus = Game.Instance->GetSubsystem<USignalSubsystem>();
    const auto Shared = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
    const auto Live = FQuestTagComposer::ResolveStateFactTag(Graph.Tag, EQuestStateLeaf::Live);
    const FString Prefix = TEXT("SimpleQuest.Automation.") + UniqueName() + TEXT(".");
    FGameplayTag Other, Absent;
    const FScopedFixtureGameplayTags Tags(TEXT("SimpleQuest"), TEXT("SimpleQuest"),
        {{Other, *(Prefix + TEXT("Other"))}, {Absent, *(Prefix + TEXT("Absent"))}});
    const auto Writer = World->ReserveProjection(Prefix);
    if (!Writer.IsValid() || !Graph.Start(Game)) return false;
    World->AddFact(Shared);
    World->CommitProjection(Writer, {Other}, 1);
    const auto Before = World->GetAllFacts();
    if (!TestTrue(TEXT("Both owners and a shared fact are present"),
        Before.Contains(Live) && Before.Contains(Other) && Before.Contains(Shared))) return false;
    int32 Changes = 0, Transitions = 0, PendingDeliveries = 0;
    TStrongObjectPtr<UQuestExtensionListener> Listener(NewObject<UQuestExtensionListener>());
    Listener->Callback = [&] { ++Transitions; };
    FOnSignalReceived Event;
    Event.BindDynamic(Listener.Get(), &UQuestExtensionListener::ReceiveDynamic);
    Bus->SubscribeMessageDynamic(Shared, Event, FSignalRoutingDefaults::ExactOnly);
    TStrongObjectPtr<UQuestExtensionListener> Peer(NewObject<UQuestExtensionListener>());
    Peer->Callback = [&] { ++PendingDeliveries; };
    Bus->SubscribeMessage(Absent, Peer.Get(), &UQuestExtensionListener::Receive, FSignalRoutingDefaults::ExactOnly);

    const auto Watch = World->OnAnyFactChanged.AddLambda([&] { ++Changes; });
    ON_SCOPE_EXIT
    {
        World->OnAnyFactChanged.Remove(Watch);
        Bus->UnsubscribeListener(Listener.Get());
        Bus->UnsubscribeListener(Peer.Get());
    };
    AddExpectedMessage(TEXT("RestoreFacts rejected. Reserved fact"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    World->RestoreFacts({});
    TestTrue(TEXT("A rejected full restore cannot partially clear shared facts"),
        World->GetAllFacts().OrderIndependentCompareEqual(Before));
    FString Reason;
    for (auto Key : {Live, Other, Absent})
    {
        auto Invalid = Before;
        Invalid.Remove(Shared);
        if (Key == Live) Invalid.Remove(Key);
        else Invalid.Add(Key, Key == Other ? 2 : 0);
        TestFalse(TEXT("No protected removal, counter edit or insertion"), World->TryRestoreFacts(Invalid, Reason));
        TestTrue(TEXT("Conflict names its key"), Reason.Contains(Key.ToString()));
        TestTrue(TEXT("No partial writes"), World->GetAllFacts().OrderIndependentCompareEqual(Before));
    }
    TestFalse(TEXT("Explicit empty map also conflicts"), World->TryRestoreFacts({}, Reason));
    TestEqual(TEXT("Rejection is silent to observers"), Changes, 0);

    auto WithoutShared = Before;
    WithoutShared.Remove(Shared);
    bool Reentered = false;
    const auto Nested = World->OnAnyFactChanged.AddLambda([&]
    {
        if (Reentered) return;
        Reentered = true;
        TestTrue(TEXT("First notification sees the complete map"), World->GetAllFacts().OrderIndependentCompareEqual(WithoutShared));
        World->RestoreFacts(Before);
    });
    const bool Restored = World->TryRestoreFacts(WithoutShared, Reason);
    World->OnAnyFactChanged.Remove(Nested);
    TestTrue(TEXT("Reserved counts matched and stale diagnostic cleared"), Restored && Reason.IsEmpty() && Reentered);
    TestTrue(TEXT("The nested replacement remains current"), World->GetAllFacts().OrderIndependentCompareEqual(Before));
    TestEqual(TEXT("One bulk event per successful operation"), Changes, 2);
    TestEqual(TEXT("No single-fact addition or removal"), Transitions, 0);

    {
        UWorldStateSubsystem::FProjectionBatch Batch(World, Writer);
        World->CommitProjection(Writer, {Absent}, 1);
        auto Busy = World->GetAllFacts();
        Busy.Add(Shared, 7);
        TestFalse(TEXT("Pending owner blocks full replacement even at matching counts"), World->TryRestoreFacts(Busy, Reason));
        TestTrue(TEXT("Busy reported without publishing"), Reason.Contains(TEXT("Busy")) && Changes == 2 && World->GetFactValue(Shared) == 1);
        World->RestoreSharedFacts({{Shared, 3}, {Live, 9}, {Other, 9}});
        TestTrue(TEXT("Partial import touches only shared facts"), World->GetFactValue(Shared) == 3
            && World->GetFactValue(Live) == 1 && World->GetFactValue(Other) == 1 && World->HasFact(Absent));
        TestEqual(TEXT("No early delivery from the open batch"), PendingDeliveries, 0);
    }
    TestEqual(TEXT("The reserved change is delivered once"), PendingDeliveries, 1);
    TestEqual(TEXT("Bulk import also skipped individual signals"), Transitions, 0);
    FSimpleQuestSaveSnapshot Checkpoint;
    if (!TestEqual(TEXT("The live session can still save"), API::TryCaptureWithoutAdvancing(Game.World, Checkpoint),
        EQuestSnapshotCaptureResult::Captured)) return false;
    Game.Instance->GetSubsystem<UQuestManagerSubsystem>()->ResetQuestsOnly();
    TestTrue(TEXT("Reset releases only the quest"), !World->HasFact(Live) && World->HasFact(Other) && World->GetFactValue(Shared) == 3);
    if (!RestoreChecked(*this, Game.World, Checkpoint)) return false;
    API::ResetQuestState(Game.World);
    TestTrue(TEXT("New game clears shared facts but respects independent owners"), !World->HasFact(Live) && World->HasFact(Other) && !World->HasFact(Shared));
    World->CommitProjection(Writer, {Other}, 1);
    World->RestoreSharedFacts({});
    if (!RestoreChecked(*this, Game.World, Checkpoint)) return false;
    TestTrue(TEXT("The session restores its history and shared facts without reverting a peer"),
        Graph.Get(Game) && World->HasFact(Live) && World->GetFactValue(Shared) == 3 && World->GetFactValue(Other) == 2);
    TestEqual(TEXT("No redelivery during restore"), PendingDeliveries, 1);
    return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestPendingFactTest, "SimpleQuest.Ownership.IndependentProjection", QuestCompilePublicationTests::Flags)
bool FQuestPendingFactTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	// Simulate a separate module reserving the namespace before quests initialize.
	// Filter by this game's outer so another PIE instance is never a participant.
	using API = USimpleQuestBlueprintLibrary;
	const auto Shared = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	{
		TStrongObjectPtr<UGameInstance> Contender(NewObject<UGameInstance>(GEngine));
		FGuid Other;
		const auto Reservation = FCoreUObjectDelegates::OnObjectConstructed.AddLambda(
			[Outer = Contender.Get(), &Other](UObject* Object)
			{
				if (!IsInGameThread() || !Object || Object->GetOuter() != Outer) return;
				if (auto* Facts = Cast<UWorldStateSubsystem>(Object))
					Other = Facts->ReserveProjection(FQuestTagComposer::StateNamespace);
			});
		AddExpectedError(TEXT("for quests. A world writer already owns an overlapping namespace."), EAutomationExpectedErrorFlags::Contains, 1);
		Contender->InitializeStandalone();
		FCoreUObjectDelegates::OnObjectConstructed.Remove(Reservation);
		auto* Context = Contender->GetWorld();
		ON_SCOPE_EXIT
		{
			Contender->Shutdown();
			GEngine->DestroyWorldContext(Context);
			Context->DestroyWorld(false);
		};
		auto* Registry = Contender->GetSubsystem<UQuestStateSubsystem>();
		auto* Facts = Contender->GetSubsystem<UWorldStateSubsystem>();
		if (!TestTrue(TEXT("The other module registered first"), Other.IsValid() && Registry && Facts)) return false;
		Facts->AddFact(Shared);
		const auto Session = Registry->GetSessionGeneration();
		int32 Changes = 0;
		const auto Watch = Facts->OnAnyFactChanged.AddLambda([&Changes] { ++Changes; });
		API::ResetQuestState(Context);
		TestFalse(TEXT("A failed reservation refuses Apply"), API::TryApplyQuestSnapshot(Context, FSimpleQuestSaveSnapshot{}));
		Facts->OnAnyFactChanged.Remove(Watch);
		TestEqual(TEXT("No session replacement"), Registry->GetSessionGeneration(), Session);
		TestEqual(TEXT("No changes were published"), Changes, 0);
		TestEqual(TEXT("Shared progress survives both requests"), Facts->GetFactValue(Shared), 1);
	}

	const FQuestWorld Game;
	auto* World = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
	auto* Signals = Game.Instance->GetSubsystem<USignalSubsystem>();
	const FString Prefix = TEXT("SimpleQuest.Automation.") + UniqueName() + TEXT(".");
	FGameplayTag Tag;
	const FScopedFixtureGameplayTags Tags(TEXT("SimpleQuest"), TEXT("SimpleQuest"), {{Tag, *(Prefix + TEXT("Live"))}});
	const auto Writer = World->ReserveProjection(Prefix);
	if (!Writer.IsValid()) return false;
	TStrongObjectPtr<UQuestEditingStartObserver> Listener(NewObject<UQuestEditingStartObserver>());
	bool Observed = false;
	Listener->FirstStart = [&] { Observed = true; };
	Signals->SubscribeMessage(Tag, Listener.Get(), &UQuestEditingStartObserver::ObserveFact, FSignalRoutingDefaults::ExactOnly);
	{
		UWorldStateSubsystem::FProjectionBatch Commit(World, Writer);
		World->CommitProjection(Writer, {Tag}, 1);
		// World->RestoreFacts({});
		World->RestoreSharedFacts({});
		TestFalse(TEXT("No early publication"), Observed);
	}
	TestTrue(TEXT("Unrelated restore preserves the value"), World->HasFact(Tag));
	TestTrue(TEXT("Unrelated restore also preserves its delivery"), Observed);
	for (const auto& Conflict : {Prefix, Prefix + TEXT("Child."), FString(TEXT("SimpleQuest.Automation."))})
	{
		// World->RestoreFacts({{Shared, 2}});
		World->RestoreSharedFacts({{Shared, 2}});
		const auto FailedWriter = World->ReserveProjection(Conflict);
		TestFalse(TEXT("Conflicting registration is rejected"), FailedWriter.IsValid());
		for (const auto Rejected : {FailedWriter, FGuid::NewGuid()})
		{
			World->RestoreProjection(Rejected, {});
			TestEqual(TEXT("A rejected writer cannot clear shared progress"), World->GetFactValue(Shared), 2);
			World->RestoreSnapshot(Rejected, {{Shared, 5}});
			TestEqual(TEXT("A rejected writer cannot replace the shared snapshot"), World->GetFactValue(Shared), 2);
			TestEqual(TEXT("The registered owner's contribution survives"), World->GetFactValue(Tag), 1);
		}
	}
	// World->RestoreFacts({});
	World->RestoreSharedFacts({});
	TestFalse(TEXT("The shared restore API still owns shared facts"), World->HasFact(Shared));
	World->AddFact(Shared);
	FSimpleQuestSaveSnapshot Checkpoint;
	if (!TestEqual(TEXT("Capture with independent writers"), USimpleQuestBlueprintLibrary::TryCaptureWithoutAdvancing(Game.World, Checkpoint),
		EQuestSnapshotCaptureResult::Captured)) return false;
	Game.Instance->GetSubsystem<UQuestManagerSubsystem>()->ResetQuestsOnly();
	TestTrue(TEXT("Quest reset preserves both neighbours"), World->HasFact(Shared) && World->HasFact(Tag));
	USimpleQuestBlueprintLibrary::ResetQuestState(Game.World);
	TestTrue(TEXT("New game clears only the shared neighbour"), !World->HasFact(Shared) && World->HasFact(Tag));
	World->ClearFact(Shared);
	World->CommitProjection(Writer, {Tag}, 1);
	if (!RestoreChecked(*this, Game.World, Checkpoint)) return false;
	TestTrue(TEXT("Load replaces shared facts but preserves the other writer's current contribution"),
		World->GetFactValue(Shared) == 1 && World->GetFactValue(Tag) == 2);
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestFactOwnershipTest, "SimpleQuest.Ownership.FactDelivery", QuestCompilePublicationTests::Flags)
bool FQuestFactOwnershipTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	const auto Shared = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	FCountingGraph Graph;
	if (!Graph.Build()) return false;
	const auto Owned = FQuestTagComposer::ResolveStateFactTag(Graph.Tag, EQuestStateLeaf::Blocked);
	if (!Owned.IsValid()) return false;
	for (const bool NewGame : {false, true})
	for (bool External : {false,true})
	for (bool Remove : {false,true})
	for (bool Reverse : {false,true})
	{
		const FQuestWorld Game;
		auto* World = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
		auto* Signals = Game.Instance->GetSubsystem<USignalSubsystem>();
		const auto Tag = External ? Shared : Owned;
		const auto Add = [&] { if (External) World->AddFact(Tag); else API::SetQuestBlocked(Game.World, Graph.Tag, {}, false); };
		if (Remove) Add();
		TStrongObjectPtr<UQuestEditingStartObserver> A(NewObject<UQuestEditingStartObserver>()), B(NewObject<UQuestEditingStartObserver>());
		int32 Delivered[2] = {};
		for (int32 Index : {0,1})
		{
			auto* Sink = (Index == int32(Reverse)) ? A.Get() : B.Get();
			Sink->FirstStart = [&,Index]
			{
				++Delivered[Index];
				if (Index != 0) return;
				if (NewGame) API::ResetQuestState(Game.World);
				else Game.Instance->GetSubsystem<UQuestManagerSubsystem>()->ResetQuestsOnly();
			};
			if (Remove) Signals->SubscribeMessage(Tag, Sink, &UQuestEditingStartObserver::ObserveFactRemoved, FSignalRoutingDefaults::ExactOnly);
			else Signals->SubscribeMessage(Tag, Sink, &UQuestEditingStartObserver::ObserveFact, FSignalRoutingDefaults::ExactOnly);
		}
		if (!Remove) Add();
		else if (External) World->RemoveFact(Tag);
		else API::ClearQuestBlocked(Game.World, Graph.Tag);
		TestEqual(TEXT("First listener resets the session"), Delivered[0], 1);
		TestEqual(TEXT("Only delivery for the replaced owner stops"), Delivered[1], External && !NewGame ? 1 : 0);
		TestEqual(TEXT("Reset keeps unrelated data"), World->HasFact(Shared), External && !NewGame && !Remove);
	}
	const FQuestWorld Game;
	auto* World = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
	auto* Signals = Game.Instance->GetSubsystem<USignalSubsystem>();
	const auto Base = TEXT("SimpleQuest.Automation.") + UniqueName();
	FGameplayTag A, A2, B, Common;
	const FScopedFixtureGameplayTags Tags(TEXT("SimpleQuest"), TEXT("SimpleQuest"), {
		{A, *(Base+TEXT(".First.One"))},{A2, *(Base+TEXT(".First.Two"))},
		{B, *(Base+TEXT(".Second.One"))},{Common, *(Base+TEXT(".Common"))}});
	const auto Owner = World->ReserveProjection(Base + TEXT(".First."));
	const auto Other = World->ReserveProjection(Base + TEXT(".Second."));
	World->CommitProjection(Owner, {A,A2}, 1);
	World->CommitProjection(Other, {B}, 1);
	World->AddFact(Common);
	TStrongObjectPtr<UQuestEditingStartObserver> Sink(NewObject<UQuestEditingStartObserver>());
	const auto RootTag = A.RequestDirectParent().RequestDirectParent();
	auto Handle = Signals->SubscribeMessage(RootTag, Sink.Get(), &UQuestEditingStartObserver::ObserveFact);
	TArray<FGameplayTag> Seen;
	World->ReplayFacts(RootTag, FSignalRoutingDefaults::HierarchicalSubscribe, Handle, [&](FGameplayTag Key)
	{
		Seen.Add(Key);
		if (Seen.Num() == 1) World->RestoreProjection(Owner, {{A,2},{A2,2}});
	});
	TestTrue(TEXT("Replay skips replaced keys but keeps all independent keys"),
		Seen.Num() && Seen.Contains(B) && Seen.Contains(Common) && Seen.Num() == ((Seen[0] == A || Seen[0] == A2) ? 3 : 2));
	TestEqual(TEXT("Other writer preserved"), World->GetFactValue(B), 1);
	TestEqual(TEXT("Unreserved fact preserved"), World->GetFactValue(Common), 1);
	Seen.Reset();
	World->ReplayFacts(RootTag, FSignalRoutingDefaults::HierarchicalSubscribe, Handle, [&](FGameplayTag Key)
	{
		Seen.Add(Key);
		Signals->UnsubscribeFromChannel(RootTag, Sink.Get());
	});
	TestEqual(TEXT("Unsubscribed replay stops"), Seen.Num(), 1);
	// World->RestoreFacts({});
	World->RestoreSharedFacts({});
	TestTrue(TEXT("Full shared load respects projections"), !World->HasFact(Common) && World->HasFact(B) && World->HasFact(A));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestReplyModelTest, "SimpleQuest.Ownership.ReplyTrace", QuestCompilePublicationTests::Flags)
bool FQuestReplyModelTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FCountingGraph A, B;
	SetReplay(*A.Source.Graph,true);
	SetReplay(*B.Source.Graph,true);
	if (!A.Build() || !B.Build()) return false;
	const FQuestWorld Game;
	const TStrongObjectPtr<UWorld> PinnedWorld(Game.World);
	const TStrongObjectPtr<UQuestlineGraph> RootA(A.Source.Graph), RootB(B.Source.Graph);
	auto* Manager = Game.Instance->GetSubsystem<UQuestManagerSubsystem>();
	auto* Function = Manager->FindFunction(TEXT("SubmitReply"));
	if (!Function || !Function->HasAnyFunctionFlags(FUNC_BlueprintCallable)) return false;
	const auto* Argument = FindFProperty<FStructProperty>(Function, TEXT("Ticket"));
	const auto* Result = CastField<FBoolProperty>(Function->GetReturnProperty());
	if (!Argument || !Result) return false;
	const auto ReturnBP = [&](const FQuestCommandTicket& Reply)
	{
		FStructOnScope Params(Function);
		*Argument->ContainerPtrToValuePtr<FQuestCommandTicket>(Params.GetStructMemory()) = Reply;
		Manager->ProcessEvent(Function, Params.GetStructMemory());
		return Result->GetPropertyValue_InContainer(Params.GetStructMemory());
	};

	// Tiny independent model. Each actor gets an outstanding answer. An end revokes one, a reset revokes both.
	for (int32 Mask = 0; Mask != 8; ++Mask)
	{
		API::ResetQuestState(Game.World);
		if (!A.Start(Game) || !B.Start(Game)) return false;
		const FQuestCommandTicket Replies[] = {Manager->PrepareCancellation(A.Tag), Manager->PrepareCancellation(B.Tag)};
		const bool Reset = (Mask & 4) != 0;
		if (Reset) API::ResetQuestState(Game.World);
		else
		{
			if (Mask & 1) API::EndQuestlineRun(Game.World, A.Source.Graph);
			if (Mask & 2) API::EndQuestlineRun(Game.World, B.Source.Graph);
		}
		const bool Replaced[] = {Reset || (Mask & 1), Reset || (Mask & 2)};
		if (Replaced[0] && !A.Start(Game)) return false;
		if (Replaced[1] && !B.Start(Game)) return false;
		if (Mask == 7) CollectGarbage(RF_NoFlags);
		const int32 First = Reset ? 1 : 0;
		for (const int32 Index : {First, 1-First})
		{
			TestEqual(TEXT("BP answer matches its original activation"), ReturnBP(Replies[Index]), !Replaced[Index]);
			TestFalse(TEXT("No replay through C++"), Manager->SubmitReply(Replies[Index]));
		}
		TestEqual(TEXT("A matches the reference model"), A.Get(Game) != nullptr, Replaced[0]);
		TestEqual(TEXT("B matches the reference model"), B.Get(Game) != nullptr, Replaced[1]);
	}
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestCommandOriginTest, "SimpleQuest.Ownership.GameAdapter", QuestCompilePublicationTests::Flags)
bool FQuestCommandOriginTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FCountingGraph A, B;
	if (!A.Build() || !B.Build()) return false;
	const FQuestWorld Game;
	auto* Caller = Game.World->SpawnActor<AActor>();
	const TStrongObjectPtr<UQuestEditingStartObserver> Listener(NewObject<UQuestEditingStartObserver>());
	Game.Instance->GetSubsystem<USignalSubsystem>()->SubscribeMessage(A.Tag, Listener.Get(), &UQuestEditingStartObserver::Observe, FSignalRoutingDefaults::ExactOnly);
	if (!A.Start(Game) || !Caller || !Listener->Starts) return false;
	const auto OldReply = Listener->LastStarted;
	auto* Manager = Game.Instance->GetSubsystem<UQuestManagerSubsystem>();
	const auto RetiredStart = Manager->PrepareRestart(B.Source.Graph);
	if (!TestTrue(TEXT("A restart was actually issued"), RetiredStart.IsValid())) return false;
	bool Replied = false;
	Game.World->GetTimerManager().SetTimerForNextTick([&]
	{
		API::DeactivateQuest(Game.World, A.Tag, OldReply);
		TestFalse(TEXT("Deferred start belongs to the previous session"), Manager->SubmitReply(RetiredStart));
		Replied = true;
	});
	API::ResetQuestState(Game.World);
	auto* NewObjective = A.Start(Game);
	if (!NewObjective) return false;
	NewObjective->SetCurrentElements(2);
	Game.World->GetTimerManager().Tick(0.01f);
	TestTrue(TEXT("The delayed callback ran"), Replied);
	TestTrue(TEXT("A delayed reply cannot cancel the replacement at 2/3"),
		A.Get(Game) == NewObjective && NewObjective->GetCurrentElements() == 2);
	TestNull(TEXT("Retired work cannot start the neighboring graph"), B.Get(Game));
	const auto Live = Listener->LastStarted;
	API::DeactivateQuest(Caller, B.Tag, Live);
	TestTrue(TEXT("Wrong addressee does not consume a reply"), A.Get(Game) == NewObjective);
	API::DeactivateQuest(Caller, A.Tag, Live);
	TestNull(TEXT("A listener can return the current request"), A.Get(Game));
	TestFalse(TEXT("The same reply is spent"), Game.Instance->GetSubsystem<UQuestManagerSubsystem>()->SubmitReply(Live.Cancellation));

	// T01. A new request has the same semantics from a game actor, a new BP or its child.
	API::StartQuestline(Caller, B.Source.Graph);
	TestNotNull(TEXT("An ordinary actor can start a new graph"), B.Get(Game));
	API::SetQuestBlocked(Game.World, B.Tag, {}, false);
	TestTrue(TEXT("Initially blocked for the public channel"), API::IsQuestBlocked(Game.World, B.Tag));
	Game.Instance->GetSubsystem<USignalSubsystem>()->PublishMessage(
		FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Channel.ClearBlockRequest")), FQuestClearBlockRequestEvent(B.Tag));
	TestFalse(TEXT("A fresh SimpleCore request still works"), API::IsQuestBlocked(Game.World, B.Tag));
	UClass* Parent = AActor::StaticClass();
	for (int32 Index = 0; Index != 2; ++Index)
	{
		const auto Name = FName(*(TEXT("BP_Input_") + FGuid::NewGuid().ToString(EGuidFormats::Digits)));
		auto* BP = FKismetEditorUtilities::CreateBlueprint(Parent, CreatePackage(*(TEXT("/Temp/") + Name.ToString())), Name, BPTYPE_Normal);
		if (!BP || !BP->GeneratedClass) return false;
		Parent = BP->GeneratedClass.Get();
		auto* Button = Game.World->SpawnActor<AActor>(Parent);
		if (!Button) return false;
		API::SetQuestBlocked(Game.World, B.Tag, {}, false);
		TestTrue(TEXT("World sets block"), API::IsQuestBlocked(Button, B.Tag));
		API::ClearQuestBlocked(Button, B.Tag);
		TestFalse(TEXT("New Blueprint clears the same block without configuration"), API::IsQuestBlocked(Game.World, B.Tag));
		API::ClearQuestBlocked(Game.World, B.Tag);
	}
	API::DeactivateQuest(Game.World, B.Tag);
	TestNull(TEXT("Fresh game input still works"), B.Get(Game));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestTargetPartitionTest, "SimpleQuest.Ownership.TargetPartition", QuestCompilePublicationTests::Flags)
bool FQuestTargetPartitionTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FCountingGraph Graph;
	auto* First = StartFirst(*Graph.Source.Graph);
	if (!First) return false;
	First->ObjectiveClass = UInteractAllTargetsObjective::StaticClass();
	AssignMissingPlacementIds(*Graph.Source.Graph);
	FQuestlineGraphCompiler Compiler;
	if (!Compiler.Compile(Graph.Source.Graph)) return false;
	const auto Tag = StepTag(*Graph.Source.Graph, TEXT("First"));
	const FQuestWorld Game;
	// Both BeginPlay registrations need to run in the same timer pass.
	auto* A = SpawnTrigger(*Game.World, FGameplayTagContainer(Tag), false);
	auto* B = SpawnTrigger(*Game.World, FGameplayTagContainer(Tag));
	if (!TestEqual(TEXT("Both map actors registered"), API::GetActiveTriggersForTag(Game.World, Tag).Num(), 2)) return false;
	API::StartQuestline(Game.World, Graph.Source.Graph);
	auto* Objective = Cast<UInteractAllTargetsObjective>(API::GetActiveObjectiveForTag(Game.World, Tag));
	if (!TestNotNull(TEXT("Two participants installed"), Objective)) return false;
	FSimpleQuestObjectiveSaveState State;
	TestFalse(TEXT("A missing schema cannot prove progress"), Objective->AcceptsProgress(State));
	State.bHasState = true;
	State.TargetSchema = 1;
	State.PendingTargets.Add(FSoftObjectPath(A->GetOwner()));
	TestFalse(TEXT("A missing participant is a refusal"), Objective->AcceptsProgress(State));
	State.SatisfiedTargets.Add(FSoftObjectPath(B->GetOwner()));
	TestTrue(TEXT("Each actor in exactly one partition"), Objective->AcceptsProgress(State));
	State.SatisfiedTargets.Append(State.PendingTargets);
	TestFalse(TEXT("Conflicting partitions are refused"), Objective->AcceptsProgress(State));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestPreflightDefinitionTest, "SimpleQuest.Ownership.DefinitionChange", QuestCompilePublicationTests::Flags)
bool FQuestPreflightDefinitionTest::RunTest(const FString&)
{
	using namespace QuestCompilePublicationTests;
	using API = USimpleQuestBlueprintLibrary;
	FCountingGraph A, B;
	if (!A.Build() || !B.Build()) return false;
	const FQuestWorld Writer;
	auto* Old = B.Start(Writer);
	if (!Old) return false;
	Old->SetCurrentElements(2);
	const auto Save = API::CaptureQuestState(Writer.World);
	if (!TestEqual(TEXT("B recorded one placement"), Save.RequiredPlacements.Num(), 1)) return false;
	const FQuestWorld Reader;
	auto* Live = A.Start(Reader);
	if (!Live) return false;
	Live->SetCurrentElements(1);
	const auto* State = Reader.Instance->GetSubsystem<UQuestStateSubsystem>();
	const auto Entries = State->GetEntryCount(A.Tag);
	if (!TestTrue(TEXT("A has a history to protect"), Entries > 0)) return false;
	auto* Published = B.Source.Graph->GetCompiledNodes().FindRef(B.Tag.GetTagName()).Get();
	if (!Published) return false;
	auto* Field = FindFProperty<FSoftClassProperty>(Published->GetClass(), TEXT("QuestObjective"));
	if (!Field) return false;
	auto& Type = *Field->ContainerPtrToValuePtr<TSoftClassPtr<UQuestObjective>>(Published);
	const auto Original = Type;
	for (auto* Replacement : {UQuestEditingObjectiveProbe::StaticClass(), static_cast<UClass*>(nullptr)})
	{
		Type = Replacement;
		API::RestoreQuestState(Reader.World, Save);
		FString Failure;
		TestFalse(TEXT("Incompatible objective rejected"), API::IsQuestRestoreComplete(Reader.World, Failure));
		TestTrue(TEXT("Report identifies B and placement"), Failure.Contains(B.Source.Graph->GetPathName()) &&
			Failure.Contains(Save.RequiredPlacements.CreateConstIterator().Key().ToString()));
		TestTrue(TEXT("Same A, with prior progress"), A.Get(Reader) == Live && Live->GetCurrentElements() == 1);
		TestEqual(TEXT("A retains its history"), State->GetEntryCount(A.Tag), Entries);
		TestEqual(TEXT("B history was never installed"), State->GetEntryCount(B.Tag), 0);
	}
	Type = Original;
	if (!RestoreChecked(*this, Reader.World, Save)) return false;
	TestTrue(TEXT("Compatible B replaces A and recovers 2/3"), !A.Get(Reader) && B.Get(Reader) && B.Get(Reader)->GetCurrentElements() == 2);
	return !HasAnyErrors();
}

class FQuestGroupFirstSignalReachesColdListener : public FAutomationTestBase
{
public:
	using FAutomationTestBase::FAutomationTestBase;
	bool RunVariant(const FString& Scenario);
};

bool FQuestGroupFirstSignalReachesColdListener::RunVariant(const FString& Scenario)
{
	using namespace QuestCompilePublicationTests;
	const FString Root = TEXT("/Game/SimpleQuestAutomation/") + UniqueName();
	QuestTestFixtures::FCompileFixture Source(*(Root / TEXT("QL_Sender")));
	QuestTestFixtures::FCompileFixture Receiver(*(Root / TEXT("QL_Listener")));
	Source.Graph->SetQuestlineID(UniqueName());
	Receiver.Graph->SetQuestlineID(UniqueName());
	const FSoftObjectPath ReceiverPath(Receiver.Graph);
	const FString ReceiverPackage = Receiver.Package->GetName();
	const FString Filename = FPackageName::LongPackageNameToFilename(ReceiverPackage, FPackageName::GetAssetPackageExtension());
	const FString GroupName = FQuestTagComposer::ActivationGroupNamespace + UniqueName();
	const FString SenderGroupName = GroupName + TEXT(".Child");
	const FString IndependentGroupName = FQuestTagComposer::ActivationGroupNamespace + UniqueName();
	FGameplayTag Group, SenderGroup, IndependentGroup;
	const FScopedFixtureGameplayTags GroupTags(TEXT("SimpleQuest"), TEXT("SimpleQuest"),
		{{Group, *GroupName}, {SenderGroup, *SenderGroupName}, {IndependentGroup, *IndependentGroupName}});
	const bool bReset = Scenario != TEXT("Delivery");
	const bool bPublishAgain = Scenario == TEXT("IndependentPublicationAfterReset");
	auto* Work = StartFirst(*Source.Graph);
	if (!Work) return false;
	Work->EnsureDeactivationPinsForAutowire();
	auto* Sender = AddNode<UQuestlineNode_ActivationGroupEntry>(*Source.Graph->QuestlineEdGraph);
	Sender->SetGroupTag(SenderGroup);
	const auto ConnectListener = [&](UQuestlineGraph& Graph, int32 Index, FGameplayTag ListenOn)
	{
		TArray<UQuestlineNode_Step*> Steps;
		Graph.QuestlineEdGraph->GetNodesOfClass(Steps);
		auto* Listener = AddNode<UQuestlineNode_ActivationGroupExit>(*Graph.QuestlineEdGraph);
		Listener->SetGroupTag(ListenOn);
		return Steps.IsValidIndex(Index) && Wire(Listener, TEXT("Exit"), Steps[Index], TEXT("Activate"));
	};
	if (!Wire(Work, TEXT("Deactivated"), Sender, TEXT("Enter")) || !ConnectListener(*Source.Graph, 1, Group)
		|| !ConnectListener(*Receiver.Graph, 0, SenderGroup) || !ConnectListener(*Receiver.Graph, 1, IndependentGroup)) return false;
	FQuestlineGraphCompiler Compiler;
	if (!Compiler.Compile(Source.Graph) || !Compiler.Compile(Receiver.Graph)) return false;
	const FGameplayTag ReceiverTag = StepTag(*Receiver.Graph, TEXT("First"));
	const FGameplayTag IndependentTag = StepTag(*Receiver.Graph, TEXT("Second"));
	ON_SCOPE_EXIT
	{
		if (UPackage* Loaded = FindPackage(nullptr, *ReceiverPackage))
		{
			ResetLoaders(Loaded);
			FAssetRegistryModule::PackageDeleted(Loaded);
		}
		ISimpleQuestEditorModule::Get().RegisterCompiledTags(ReceiverPackage, {});
		IFileManager::Get().Delete(*Filename);
		IFileManager::Get().DeleteDirectory(*FPaths::GetPath(Filename));
	};
	IFileManager::Get().MakeDirectory(*FPaths::GetPath(Filename), true);
	FAssetRegistryModule::AssetCreated(Receiver.Graph);
	FSavePackageArgs Args;
	Args.TopLevelFlags = RF_Public | RF_Standalone;
	if (!UPackage::SavePackage(Receiver.Package, Receiver.Graph, *Filename, Args)) return false;
	FAssetRegistryModule::GetRegistry().ScanFilesSynchronous({FPaths::ConvertRelativePathToFull(Filename)}, true);
	{
		Receiver.Package->SetDirtyFlag(false);
		const TStrongObjectPtr<UQuestlineGraph> KeepSource(Source.Graph);
		const TArray<UPackage*> Packages{Receiver.Package};
		UPackageTools::FUnloadPackageParams Unload(Packages);
		Unload.bResetTransBuffer = false;
		Receiver.Graph = nullptr;
		Receiver.Package = nullptr;
		if (!TestTrue(TEXT("The matching listener begins unloaded in the first game session"),
			UPackageTools::UnloadPackages(Unload) && ReceiverPath.ResolveObject() == nullptr)) return false;
	}
	// Keep the manager UObject reachable after shutdown, as it can be until the next GC.
	const auto Retired = MakeShared<TArray<TStrongObjectPtr<UQuestManagerSubsystem>>>();
	const auto CheckDelivery = [&]
	{
		const FQuestWorld Game;
		if (!Game.World) return false;
		Retired->Emplace(Game.Instance->GetSubsystem<UQuestManagerSubsystem>());
		TStrongObjectPtr<UQuestEditingStartObserver> Observer(NewObject<UQuestEditingStartObserver>());
		if (bReset)
		{
			auto* Signals = Game.Instance->GetSubsystem<USignalSubsystem>();
			Observer->FirstStart = [&Game, Signals, IndependentGroup, bPublishAgain]
			{
				USimpleQuestBlueprintLibrary::ResetQuestState(Game.World);
				if (bPublishAgain) Signals->PublishMessage(IndependentGroup,
					FQuestActivationGroupTriggeredEvent(IndependentGroup, FQuestObjectiveRuntimeContext{}, NAME_None));
			};
			Signals->SubscribeMessage(ReceiverTag, Observer.Get(), &UQuestEditingStartObserver::Observe, FSignalRoutingDefaults::ExactOnly);
		}
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Source.Graph);
		USimpleQuestBlueprintLibrary::DeactivateQuest(Game.World, StepTag(*Source.Graph, TEXT("First")));
		const auto* State = Game.Instance->GetSubsystem<UQuestStateSubsystem>();
		if (bReset)
		{
			const bool ResetIsolated = Observer->Starts == 1 && !Game.IsActive(*Source.Graph, TEXT("Second"))
				&& !USimpleQuestBlueprintLibrary::IsQuestLive(Game.World, ReceiverTag)
				&& State->GetEntryCount(ReceiverTag) == 0 && State->GetEntryCount(StepTag(*Source.Graph, TEXT("Second"))) == 0
				&& USimpleQuestBlueprintLibrary::IsQuestLive(Game.World, IndependentTag) == bPublishAgain
				&& State->GetEntryCount(IndependentTag) == (bPublishAgain ? 1 : 0);
			if (!ResetIsolated || !bPublishAgain) return ResetIsolated;

			USimpleQuestBlueprintLibrary::ResetQuestState(Game.World);
			Game.Instance->GetSubsystem<USignalSubsystem>()->PublishMessage(IndependentGroup,
				FQuestActivationGroupTriggeredEvent(IndependentGroup, FQuestObjectiveRuntimeContext{}, TEXT("ExternalSource")));
			TestEqual(TEXT("The legacy source label is diagnostic, not a lifetime"), State->GetEntryCount(IndependentTag), 1);

			// An explicit new game keeps the warm listener. Loading another slot must
			// agree with a fresh instance loading that same slot, with no source roots.
			const auto LoadEmptySlot = [&](const FQuestWorld& Target)
			{
				USimpleQuestBlueprintLibrary::RestoreQuestState(Target.World, FSimpleQuestSaveSnapshot{});
				Target.Instance->GetSubsystem<USignalSubsystem>()->PublishMessage(IndependentGroup,
					FQuestActivationGroupTriggeredEvent(IndependentGroup, FQuestObjectiveRuntimeContext{}, NAME_None));
				return Target.Instance->GetSubsystem<UQuestStateSubsystem>()->GetEntryCount(IndependentTag);
			};
			const FQuestWorld Fresh;
			const auto ColdCount = LoadEmptySlot(Fresh);
			return TestEqual(TEXT("Another slot has the same passive subscribers after prior play as on a cold load"),
				LoadEmptySlot(Game), ColdCount);
		}
		return Game.IsActive(*Source.Graph, TEXT("Second"))
			&& USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(Game.World, ReceiverTag) != nullptr
			&& State->GetEntryCount(ReceiverTag) == 1 && State->GetEntryCount(StepTag(*Source.Graph, TEXT("Second"))) == 1;
	};
	const bool bCold = TestTrue(TEXT("First delivery honors the source session with a cold listener"), CheckDelivery());
	const bool bResident = TestTrue(TEXT("Delivery honors the same session boundaries with a resident listener"), CheckDelivery());
	// The listener is now resident, but the streamable manager still owes the warm-up its callback.
	const auto Instances = [Retired]
	{
		TSet<TWeakObjectPtr<UQuestNodeBase>> Nodes;
		for (const auto& Manager : *Retired)
			ForEachObjectWithOuter(Manager.Get(), [&Nodes](UObject* Object)
			{
				if (auto* Node = Cast<UQuestNodeBase>(Object)) Nodes.Add(Node);
#if UE_VERSION_OLDER_THAN(5, 8, 0)
			}, false);
#else
			}, EGetObjectsFlags::None);
#endif
		return Nodes;
	};
	const auto Previous = Instances();
	const uint64 Dispatched = GFrameCounter;
	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, Instances, Previous, Dispatched]
	{
		if (GFrameCounter < Dispatched + 2) return false;
		TestTrue(TEXT("A delayed warm-up cannot repopulate a retired manager"), Instances().Difference(Previous).IsEmpty());
		return true;
	}));
	return bCold && bResident;
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestGroupFirstSignalReachesColdListener_Delivery, FQuestGroupFirstSignalReachesColdListener, "SimpleQuest.Runtime.ActivationGroup.FirstSignalReachesColdListener.Delivery", QuestCompilePublicationTests::Flags)
bool FQuestGroupFirstSignalReachesColdListener_Delivery::RunTest(const FString&)
{
	return RunVariant(TEXT("Delivery"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestGroupFirstSignalReachesColdListener_IndependentPublicationAfterReset, FQuestGroupFirstSignalReachesColdListener, "SimpleQuest.Runtime.ActivationGroup.FirstSignalReachesColdListener.IndependentPublicationAfterReset", QuestCompilePublicationTests::Flags)
bool FQuestGroupFirstSignalReachesColdListener_IndependentPublicationAfterReset::RunTest(const FString&)
{
	return RunVariant(TEXT("IndependentPublicationAfterReset"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestGroupFirstSignalReachesColdListener_ResetFromExactListener, FQuestGroupFirstSignalReachesColdListener, "SimpleQuest.Runtime.ActivationGroup.FirstSignalReachesColdListener.ResetFromExactListener", QuestCompilePublicationTests::Flags)
bool FQuestGroupFirstSignalReachesColdListener_ResetFromExactListener::RunTest(const FString&)
{
	return RunVariant(TEXT("ResetFromExactListener"));
}

class FQuestGateForwardMultiplicity : public FAutomationTestBase
{
public:
	using FAutomationTestBase::FAutomationTestBase;
	bool RunVariant(const FString& Scenario);
};

bool FQuestGateForwardMultiplicity::RunVariant(const FString& Scenario)
{
	using namespace QuestCompilePublicationTests;
	QuestTestFixtures::FCompileFixture Fixture(*(TEXT("/Temp/") + UniqueName()));
	Fixture.Graph->SetQuestlineID(UniqueName());
	auto& Root = *Fixture.Graph->QuestlineEdGraph;
	auto* First = StartFirst(*Fixture.Graph);
	if (!First) return false;
	TArray<UQuestlineNode_Step*> Steps;
	Root.GetNodesOfClass(Steps);
	auto* Second = Steps[1];
	if (First == Second || !Wire(EntryOf(Root), TEXT("Entered"), Second, TEXT("Activate"))) return false;
	const bool bDistinctDeactivations = Scenario == TEXT("SeparateDeactivations");
	const FGameplayTag Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	auto* Fact = AddNode<UQuestlineNode_PrerequisiteFactTag>(Root);
	Fact->FactTag = Solved;
	auto* Gate = AddNode<UQuestlineNode_PrereqGate>(Root);
	auto* PrereqGate = bDistinctDeactivations ? Gate : AddNode<UQuestlineNode_PrereqGate>(Root);
	if (bDistinctDeactivations)
	{
		auto* Prerequisite = AddNode<UQuestlineNode_Step>(Root);
		Prerequisite->NodeLabel = FText::FromString(TEXT("Prerequisite"));
		Prerequisite->ObjectiveClass = UQuestCompileSolvedObjective::StaticClass();
		Prerequisite->RefreshOutcomePins();
		if (!Wire(EntryOf(Root), TEXT("Entered"), Prerequisite, TEXT("Activate"))
			|| !Wire(Prerequisite, Solved.GetTagName(), Gate, TEXT("Prerequisites"))) return false;
		for (auto* Source : Steps)
		{
			Source->EnsureDeactivationPinsForAutowire();
			if (!Wire(Source, TEXT("Deactivated"), Gate, TEXT("Enter"))) return false;
		}
	}
	else
	{
		// Each completion visits the open Gate first. The second path is queued until a distinct condition changes.
		First->ObjectiveClass = UQuestCompileSolvedObjective::StaticClass();
		First->RefreshOutcomePins();
		if (!TestTrue(TEXT("An unresolved relay can be connected before its source is known"),
			Wire(Fact, TEXT("Exit"), PrereqGate, TEXT("Prerequisites"))
			&& Wire(First, Solved.GetTagName(), Gate, TEXT("Enter"))
			&& Wire(PrereqGate, TEXT("Forward"), Gate, TEXT("Enter"))
			&& Wire(First, TEXT("Any Outcome"), PrereqGate, TEXT("Enter")))) return false;
	}
	auto* Grant = AddNode<UQuestlineNode_Reward>(Root);
	auto* XP = NewObject<UXPReward>(Grant);
	const FGuid Reward = XP->RewardGuid = FGuid::NewGuid();
	FindFProperty<FIntProperty>(UXPReward::StaticClass(), TEXT("Amount"))->SetPropertyValue_InContainer(XP, 5);
	Grant->Rewards.Add(XP);
	if (!Wire(Gate, TEXT("Forward"), Grant, TEXT("Enter"))) return false;
	AssignMissingPlacementIds(*Fixture.Graph);
	FQuestlineGraphCompiler Compiler;
	if (!Compiler.Compile(Fixture.Graph)) return false;

	TArray<uint8> SaveBytes;
	{
		const FQuestWorld Game;
		TStrongObjectPtr<UQuestCompileRewardObserver> Observer(NewObject<UQuestCompileRewardObserver>());
		ObserveXP(Game, *Observer, Reward);
		USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Fixture.Graph);
		if (bDistinctDeactivations)
		{
			TestTrue(TEXT("Both sources begin live"), Game.IsActive(*Fixture.Graph, TEXT("First")) && Game.IsActive(*Fixture.Graph, TEXT("Second")));
			USimpleQuestBlueprintLibrary::DeactivateQuest(Game.World, StepTag(*Fixture.Graph, TEXT("First")));
			USimpleQuestBlueprintLibrary::DeactivateQuest(Game.World, StepTag(*Fixture.Graph, TEXT("Second")));
		}
		else
		{
			if (!Complete(Game, *Fixture.Graph, TEXT("First"), Solved)) return false;
			USimpleQuestBlueprintLibrary::ActivateQuest(Game.World, StepTag(*Fixture.Graph, TEXT("First")));
			if (!Complete(Game, *Fixture.Graph, TEXT("First"), Solved)) return false;
		}
		if (!TestEqual(TEXT("Only the open path has awarded XP so far"), Observer->Grants, bDistinctDeactivations ? 0 : 2)) return false;
		if (!Scenario.EndsWith(TEXT("AfterRestore")))
		{
			if (bDistinctDeactivations)
			{
				if (!Complete(Game, *Fixture.Graph, TEXT("Prerequisite"), Solved)) return false;
			}
			else Game.Instance->GetSubsystem<UWorldStateSubsystem>()->AddFact(Solved);
			return TestEqual(TEXT("Gate directly awards XP once per distinct arrival"), Observer->Grants, 2);
		}
		FSimpleQuestSaveSnapshot Snapshot;
		if (!TestEqual(TEXT("The pending gate can be saved"), USimpleQuestBlueprintLibrary::TryCaptureQuestState(Game.World, Snapshot),
			EQuestSnapshotCaptureResult::Captured)) return false;
		FMemoryWriter Writer(SaveBytes);
		FObjectAndNameAsStringProxyArchive Archive(Writer, false);
		Archive.ArIsSaveGame = true;
		FSimpleQuestSaveSnapshot::StaticStruct()->SerializeTaggedProperties(Archive, reinterpret_cast<uint8*>(&Snapshot), nullptr, nullptr);
		if (Archive.IsError()) return false;
	}
	FSimpleQuestSaveSnapshot Snapshot;
	FMemoryReader Reader(SaveBytes);
	FObjectAndNameAsStringProxyArchive Archive(Reader, false);
	Archive.ArIsSaveGame = true;
	FSimpleQuestSaveSnapshot::StaticStruct()->SerializeTaggedProperties(Archive, reinterpret_cast<uint8*>(&Snapshot), nullptr, nullptr);
	if (!TestTrue(TEXT("The save restores Gate history and the deferred path's queue"), !Archive.IsError()
		&& !Snapshot.GateForwardHistory.IsEmpty() && !Snapshot.DeferredEntryQueues.IsEmpty())) return false;
	const FQuestWorld Restored;
	TStrongObjectPtr<UQuestCompileRewardObserver> Observer(NewObject<UQuestCompileRewardObserver>());
	ObserveXP(Restored, *Observer, Reward);
	if (!RestoreChecked(*this, Restored.World, Snapshot)) return false;
	Restored.Instance->GetSubsystem<UWorldStateSubsystem>()->AddFact(Solved);
	return TestEqual(TEXT("A restored delayed copy cannot repeat a Gate side effect"), Observer->Grants, 0);
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestGateForwardMultiplicity_LateCopies, FQuestGateForwardMultiplicity, "SimpleQuest.Compile.GateForwardMultiplicity.LateCopies", QuestCompilePublicationTests::Flags)
bool FQuestGateForwardMultiplicity_LateCopies::RunTest(const FString&)
{
	return RunVariant(TEXT("LateCopies"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestGateForwardMultiplicity_LateCopiesAfterRestore, FQuestGateForwardMultiplicity, "SimpleQuest.Compile.GateForwardMultiplicity.LateCopiesAfterRestore", QuestCompilePublicationTests::Flags)
bool FQuestGateForwardMultiplicity_LateCopiesAfterRestore::RunTest(const FString&)
{
	return RunVariant(TEXT("LateCopiesAfterRestore"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestGateForwardMultiplicity_SeparateDeactivations, FQuestGateForwardMultiplicity, "SimpleQuest.Compile.GateForwardMultiplicity.SeparateDeactivations", QuestCompilePublicationTests::Flags)
bool FQuestGateForwardMultiplicity_SeparateDeactivations::RunTest(const FString&)
{
	return RunVariant(TEXT("SeparateDeactivations"));
}

class FQuestCrossAssetFactFollowsRename : public FAutomationTestBase
{
public:
	using FAutomationTestBase::FAutomationTestBase;
	bool RunVariant(const FString& Scenario);
};

bool FQuestCrossAssetFactFollowsRename::RunVariant(const FString& Scenario)
{
	using namespace QuestCompilePublicationTests;
	QuestTestFixtures::FCompileFixture Source(*(TEXT("/Game/SimpleQuestAutomation/") + UniqueName() + TEXT("/QL_Publisher")));
	QuestTestFixtures::FCompileFixture Receiver(*(TEXT("/Temp/") + UniqueName()));
	Source.Graph->SetQuestlineID(UniqueName());
	Receiver.Graph->SetQuestlineID(UniqueName());
	auto* Work = StartFirst(*Source.Graph);
	FQuestlineGraphCompiler Compiler;
	if (!Work) return false;
	Work->QuestGuid = FGuid::NewGuid();
	Work->ObjectiveClass = UQuestCompileSolvedObjective::StaticClass();
	Work->RefreshOutcomePins();
	if (!Compiler.Compile(Source.Graph)) return false;
	const FGameplayTag Original = StepTag(*Source.Graph, TEXT("First"));
	ON_SCOPE_EXIT { FSimpleQuestEditorUtilities::RemoveGameplayTagRedirects({Original.GetTagName()}); };
	TArray<UQuestlineNode_Step*> Steps;
	UEdGraph& Level = *Receiver.Graph->QuestlineEdGraph;
	Level.GetNodesOfClass(Steps);
	auto* Condition = AddNode<UQuestlineNode_PrerequisiteFactTag>(Level);
	Condition->FactTag = FQuestTagComposer::ResolveStateFactTag(Original, EQuestStateLeaf::Completed);
	if (!TestTrue(TEXT("The consumer references the original fact before the publisher is renamed"), Condition->FactTag.IsValid())) return false;
	auto* Gate = AddNode<UQuestlineNode_PrereqGate>(Level);
	if (!Wire(EntryOf(Level), TEXT("Entered"), Gate, TEXT("Enter")) || !Wire(Condition, TEXT("Exit"), Gate, TEXT("Prerequisites"))
		|| !Wire(Gate, TEXT("Forward"), Steps[0], TEXT("Activate")) || !Compiler.Compile(Receiver.Graph)) return false;
	const uint32 ConsumerHash = Receiver.Graph->GetCompiledSourceHash();
	Work->NodeLabel = INVTEXT("RenamedWork");
	if (!Compiler.Compile(Source.Graph)) return false;
	if (!TestTrue(TEXT("The rename publishes a redirect for the original owner"), Compiler.GetDetectedRenames().Contains(Original.GetTagName()))) return false;
	const FGameplayTag Current = StepTag(*Source.Graph, TEXT("RenamedWork"));
	const FGameplayTag CurrentFact = FQuestTagComposer::ResolveStateFactTag(Current, EQuestStateLeaf::Completed);
	TestTrue(TEXT("The current owner's completed state fact exists"), CurrentFact.IsValid());
	TestEqual(TEXT("The old fact is projected to the current owner"), FQuestTagComposer::ResolveStateFactRedirect(Condition->FactTag), CurrentFact);
	const FQuestWorld Game;
	if (!Game.World) return false;
	const FGameplayTag ReceiverTag = StepTag(*Receiver.Graph, TEXT("First"));
	TStrongObjectPtr<UQuestEditingStartObserver> Observer(NewObject<UQuestEditingStartObserver>());
	if (Scenario == TEXT("ResetFromPublisherFact"))
	{
		Observer->FirstStart = [&Game] { USimpleQuestBlueprintLibrary::ResetQuestState(Game.World); };
		Game.Instance->GetSubsystem<USignalSubsystem>()->SubscribeMessage(ReceiverTag, Observer.Get(),
			&UQuestEditingStartObserver::Observe, FSignalRoutingDefaults::ExactOnly);
	}
	const bool bReward = Scenario == TEXT("RequireFactReward");
	TStrongObjectPtr<UXPReward> Reward(NewObject<UXPReward>());
	TStrongObjectPtr<UQuestCompileRewardObserver> XP(NewObject<UQuestCompileRewardObserver>());
	AActor* Viewer = nullptr;
	FQuestRewardActivationContext GrantContext;
	if (bReward)
	{
		Viewer = Game.World->SpawnActor<AActor>();
		if (!Viewer) return false;
		GrantContext.Instigator = Viewer;
		Reward->RewardGuid = FGuid::NewGuid();
		FindFProperty<FIntProperty>(UXPReward::StaticClass(), TEXT("Amount"))->SetPropertyValue_InContainer(Reward.Get(), 25);
		auto* RequireFact = NewObject<URequireFactModifier>(Reward.Get());
		*FindFProperty<FStructProperty>(URequireFactModifier::StaticClass(), TEXT("RequiredFact"))
			->ContainerPtrToValuePtr<FGameplayTag>(RequireFact) = Condition->FactTag;
		AppendModifier(*Reward, *RequireFact);
		ObserveXP(Game, *XP, Reward->RewardGuid);
	}
	const auto IsRewardBlocked = [&]
	{
		const auto Preview = Reward->DispatchDescribeReward(Viewer, ReceiverTag);
		return Preview.Num() == 1 && !Preview[0].Blockers.IsEmpty();
	};
	const auto GrantReward = [&]
	{
		UQuestRewardNode::GrantRewardSet({Reward.Get()}, GrantContext, Game.Instance->GetSubsystem<USignalSubsystem>());
	};
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Receiver.Graph);
	USimpleQuestBlueprintLibrary::StartQuestline(Game.World, Source.Graph);
	TestFalse(TEXT("An already compiled consumer waits before the renamed step completes"), Game.IsActive(*Receiver.Graph, TEXT("First")));
	if (bReward)
	{
		TestTrue(TEXT("The reward preview requires an unset fact"), IsRewardBlocked());
		GrantReward();
		TestEqual(TEXT("The unset fact blocks the actual grant"), XP->Grants, 0);
	}
	const FGameplayTag Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	if (!Complete(Game, *Source.Graph, TEXT("RenamedWork"), Solved)) return false;
	if (Scenario == TEXT("ResetFromPublisherFact"))
	{
		const auto* State = Game.Instance->GetSubsystem<UQuestStateSubsystem>();
		const auto* Facts = Game.Instance->GetSubsystem<UWorldStateSubsystem>();
		FSimpleQuestSaveSnapshot Snapshot;
		return TestTrue(TEXT("The fact woke the other graph once and Reset cleared both the fact and its history"),
			Observer->Starts == 1 && Facts->GetFactValue(CurrentFact) == 0 && State->GetResolutionCount(Current) == 0
			&& State->GetEntryCount(ReceiverTag) == 0 && !USimpleQuestBlueprintLibrary::IsQuestLive(Game.World, ReceiverTag))
			&& TestEqual(TEXT("The new session can be captured"), USimpleQuestBlueprintLibrary::TryCaptureQuestState(Game.World, Snapshot),
				EQuestSnapshotCaptureResult::Captured);
	}
	if (bReward)
	{
		TestFalse(TEXT("The same reward preview follows the renamed owner's fact"), IsRewardBlocked());
		GrantReward();
		TestTrue(TEXT("The granted amount matches the unblocked preview"), XP->Amounts == TArray<int32>{25});
	}
	TestTrue(TEXT("The renamed step publishes its completed fact"), Game.Instance->GetSubsystem<UWorldStateSubsystem>()->HasFact(CurrentFact));
	return TestTrue(TEXT("The direct fact wakes the already compiled consumer under the renamed owner"),
		Receiver.Graph->GetCompiledSourceHash() == ConsumerHash && Game.IsActive(*Receiver.Graph, TEXT("First")));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestCrossAssetFactFollowsRename_Gate, FQuestCrossAssetFactFollowsRename, "SimpleQuest.Runtime.CrossAssetFactFollowsRename.Gate", QuestCompilePublicationTests::Flags)
bool FQuestCrossAssetFactFollowsRename_Gate::RunTest(const FString&)
{
	return RunVariant(TEXT("Gate"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestCrossAssetFactFollowsRename_RequireFactReward, FQuestCrossAssetFactFollowsRename, "SimpleQuest.Runtime.CrossAssetFactFollowsRename.RequireFactReward", QuestCompilePublicationTests::Flags)
bool FQuestCrossAssetFactFollowsRename_RequireFactReward::RunTest(const FString&)
{
	return RunVariant(TEXT("RequireFactReward"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestCrossAssetFactFollowsRename_ResetFromPublisherFact, FQuestCrossAssetFactFollowsRename, "SimpleQuest.Runtime.CrossAssetFactFollowsRename.ResetFromPublisherFact", QuestCompilePublicationTests::Flags)
bool FQuestCrossAssetFactFollowsRename_ResetFromPublisherFact::RunTest(const FString&)
{
	return RunVariant(TEXT("ResetFromPublisherFact"));
}

#endif

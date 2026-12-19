// SPDX-License-Identifier: MIT

#if WITH_DEV_AUTOMATION_TESTS

#include "Tests/QuestGraphFixture.h"
#include "Tests/QuestOperationTestObjects.h"
#include "Subsystems/QuestManagerSubsystem.h"
#include "EdGraphSchema_K2.h"
#include "Engine/Blueprint.h"
#include "Framework/Commands/GenericCommands.h"
#include "Framework/Commands/InputBindingManager.h"
#include "GraphEditorActions.h"
#include "Nodes/Groups/QuestlineNode_ActivationGroupEntry.h"
#include "Nodes/Groups/QuestlineNode_ActivationGroupExit.h"
#include "HAL/PlatformApplicationMisc.h"
#include "K2Node_IfThenElse.h"
#include "NativeGameplayTags.h"
#include "Resolver/JsonQuestDataFormat.h"
#include "Resolver/QuestBundleTransforms.h"
#include "Resolver/QuestImportOperations.h"
#include "Resolver/QuestInPlacePlan.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Misc/EngineVersionComparison.h"
#include "Nodes/QuestlineNode_Quest.h"
#include "Nodes/QuestlineNode_Entry.h"
#include "Nodes/Utility/QuestlineNode_AddFact.h"
#include "Nodes/Utility/QuestlineNode_PrereqGate.h"
#include "Nodes/QuestlineNode_Exit.h"
#include "Nodes/QuestlineNode_LinkedQuestline.h"
#include "Nodes/Prerequisites/QuestlineNode_PrerequisiteAnd.h"
#include "Nodes/Prerequisites/QuestlineNode_PrerequisiteFactTag.h"
#include "Nodes/Prerequisites/QuestlineNode_PrerequisiteOr.h"
#include "Algo/AllOf.h"
#include "Algo/Reverse.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetToolsModule.h"
#include "IAssetTools.h"
#include "BlueprintFunctionLibs/SimpleQuestBlueprintLibrary.h"
#include "QuestRuntimeFixture.h"
#include "DetailLayoutBuilder.h"
#include "EdGraphNode_Comment.h"
#include "Editor.h"
#include "TimerManager.h"
#include "Engine/Engine.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/Docking/TabManager.h"
#include "Framework/MultiBox/MultiBox.h"
#include "GraphEditor.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformProcess.h"
#include "Misc/AutomationTest.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "IDetailCustomization.h"
#include "IDetailsView.h"
#include "Layout/Children.h"
#include "PropertyEditorModule.h"
#include "PropertyHandle.h"
#include "Quests/Types/SimpleQuestSaveSnapshot.h"
#include "SGraphPanel.h"
#include "SGraphNode.h"
#include "SGraphPin.h"
#include "ScopedTransaction.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "Serialization/ObjectAndNameAsStringProxyArchive.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Events/QuestGiverRegisteredEvent.h"
#include "Quests/Types/QuestAdvancementHold.h"
#include "Subsystems/QuestStateSubsystem.h"
#include "Subsystems/SignalSubsystem.h"
#include "Subsystems/WorldStateSubsystem.h"
#include "ToolMenu.h"
#include "ToolMenus.h"
#include "Toolkit/QuestlineGraphEditor.h"
#include "Toolkit/QuestlineGraphPanel.h"
#include "Graph/QuestlineGraphSchema.h"
#include "Widgets/Docking/SDockTab.h"
#include "Widgets/SWindow.h"
#include "ConnectionDrawingPolicy.h"
#include "Rendering/DrawElements.h"
#include "UObject/Linker.h"
#include "UObject/LinkerInstancingContext.h"
#include "UObject/SavePackage.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/StructOnScope.h"
#include "Quests/Quest.h"
#include "Utilities/QuestlineGraphCompiler.h"
#include "Utilities/QuestLifecycleQuery.h"
#include "Utilities/ScopedFixtureGameplayTags.h"

#include "Tests/QuestGraphCreationTestSupport.h"
#include "Tests/QuestEntryPlayTestSupport.h"

class FQuestRunStopsDuringFanOut : public FAutomationTestBase
{
public:
	using FAutomationTestBase::FAutomationTestBase;
	bool RunVariant(const FString& Scenario);
};

bool FQuestRunStopsDuringFanOut::RunVariant(const FString& Scenario)
{
	using namespace QuestGraphEditingTests;
	FCompileFixture Fixture(*NewPackageName());
	Fixture.Graph->SetQuestlineID(TEXT("StopFanOut_") + FGuid::NewGuid().ToString(EGuidFormats::Digits));
	auto* Root = Fixture.Graph->QuestlineEdGraph.Get();
	TArray<UQuestlineNode_Entry*> Entries;
	Root->GetNodesOfClass(Entries);
	if (Entries.Num() != 1) return false;
	const auto AddStep = [&](const TCHAR* Label)
	{
		auto* Step = AddNode<UQuestlineNode_Step>(*Root);
		Step->NodeLabel = FText::FromString(Label);
		Step->ObjectiveClass = UCountingQuestObjective::StaticClass();
		return Step;
	};
	const auto Wire = [&](UEdGraphNode* From, FName Output, UEdGraphNode* To, FName Input)
	{
		return Root->GetSchema()->TryCreateConnection(From->FindPin(Output, EGPD_Output), To->FindPin(Input, EGPD_Input));
	};
	const bool bInterrupt = Scenario == TEXT("InterruptWithEnd") || Scenario == TEXT("EndWithEnd")
		|| Scenario == TEXT("InterruptWithRestart") || Scenario == TEXT("EndWithRestart");
	const bool bDeactivateFanOut = Scenario.StartsWith(TEXT("DeactivatedFanOut"));
	const bool bRootDeactivation = Scenario == TEXT("DeactivatedFanOutFromRoot");
	const bool bControl = Scenario == TEXT("DeactivatedFanOutControl");
	const bool bRestart = Scenario == TEXT("RestartDuringObjectiveDeactivation") || Scenario.EndsWith(TEXT("WithRestart"));
	const bool bReset = bRestart || Scenario == TEXT("ResetDuringObjectiveDeactivation") || Scenario == TEXT("ResetFromEndedEvent");
	const bool bFromEndedEvent = Scenario == TEXT("EndedEvent") || Scenario == TEXT("ResetFromEndedEvent");
	const bool bEndDuringObjectiveDeactivation = bRestart || Scenario == TEXT("ResetDuringObjectiveDeactivation")
		|| Scenario == TEXT("DuringObjectiveDeactivation");
	auto* Source = AddStep(TEXT("FanSource"));
	if (bEndDuringObjectiveDeactivation || bInterrupt) Source->ObjectiveClass = UQuestEditingObjectiveProbe::StaticClass();
	auto* First = AddStep(TEXT("FanA"));
	auto* Second = AddStep(TEXT("FanB"));
	if (!Wire(Entries[0], TEXT("Entered"), Source, TEXT("Activate"))) return false;
	UEdGraphNode* Emitter = Source;
	FName ExitPin = TEXT("Any Outcome");
	if (bDeactivateFanOut)
	{
		if (bRootDeactivation)
		{
			Entries[0]->bShowDeactivationPins = true;
			Entries[0]->CreatePin(EGPD_Output, TEXT("QuestDeactivated"), TEXT("Deactivated"));
			Emitter = Entries[0];
		}
		else Source->EnsureDeactivationPinsForAutowire();
		ExitPin = TEXT("Deactivated");
	}
	if (Scenario == TEXT("Forward"))
	{
		auto* Relay = AddNode<UQuestlineNode_AddFact>(*Root);
		if (!Wire(Source, ExitPin, Relay, TEXT("Enter"))) return false;
		Emitter = Relay;
		ExitPin = TEXT("Forward");
	}
	if (!Wire(Emitter, ExitPin, First, TEXT("Activate")) || !Wire(Emitter, ExitPin, Second, TEXT("Activate"))) return false;
	FQuestlineGraphCompiler Compiler;
	if (!Compiler.Compile(Fixture.Graph)) return false;
	return WithEntryTestWorld(*this, [&](UGameInstance& Instance, UWorld& World)
	{
		TStrongObjectPtr<UQuestEditingStartObserver> Observer(NewObject<UQuestEditingStartObserver>());
		// This request belongs to the game, never to the interrupted objective.
		auto* Manager = Instance.GetSubsystem<UQuestManagerSubsystem>();
		if (!Manager) return false;
		const auto Restart = bRestart ? Manager->PrepareRestart(Fixture.Graph) : FQuestCommandTicket{};
		if (bRestart && !TestTrue(TEXT("Game accepted the restart request"), Restart.IsValid())) return false;
		bool bEnded = false;
		const auto EndRun = [&]
		{
			bEnded = true;
			if (bReset)
			{
				if (bRestart) TestTrue(TEXT("The game restart was applied"), Manager->SubmitReply(Restart));
				else USimpleQuestBlueprintLibrary::ResetQuestState(&World);
			}
			else USimpleQuestBlueprintLibrary::EndQuestlineRun(&World, Fixture.Graph);
		};
		const auto Tag = [&](const TCHAR* Name)
		{
			return FGameplayTag::RequestGameplayTag(FName(Fixture.Graph->GetCompiledIdentityTag().ToString() + TEXT(".") + Name));
		};
		const auto A = Tag(TEXT("FanA"));
		const auto B = Tag(TEXT("FanB"));
		const auto SourceTag = Tag(TEXT("FanSource"));
		auto* Signals = Instance.GetSubsystem<USignalSubsystem>();
		if (bFromEndedEvent)
		{
			Observer->FirstStart = EndRun;
			Signals->SubscribeMessage(SourceTag, Observer.Get(), &UQuestEditingStartObserver::ObserveEnded, FSignalRoutingDefaults::ExactOnly);
		}
		else if (!bEndDuringObjectiveDeactivation && !bInterrupt)
		{
			if (!bControl) Observer->FirstStart = EndRun;
			for (const auto& Channel : {A, B})
				Signals->SubscribeMessage(Channel, Observer.Get(), &UQuestEditingStartObserver::Observe, FSignalRoutingDefaults::ExactOnly);
		}
		USimpleQuestBlueprintLibrary::StartQuestline(&World, Fixture.Graph);
		auto* Objective = USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(&World, SourceTag);
		TStrongObjectPtr<UQuestEditingObjectiveProbe> Probe(Cast<UQuestEditingObjectiveProbe>(Objective));
		if (bEndDuringObjectiveDeactivation || bInterrupt)
		{
			if (!TestNotNull(TEXT("An active objective with a deactivation hook"), Probe.Get())) return false;
			if (bInterrupt) Probe->OnInterruptedDeactivation = EndRun;
			else Probe->OnCompletedDeactivation = EndRun;
		}
		const auto Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
		if (Scenario.StartsWith(TEXT("EndWith"))) USimpleQuestBlueprintLibrary::EndQuestlineRun(&World, Fixture.Graph);
		else if (bInterrupt || bDeactivateFanOut)
			USimpleQuestBlueprintLibrary::DeactivateQuest(&World, bRootDeactivation ? Fixture.Graph->GetIdentityTag() : SourceTag);
		else if (!CompleteInstance(Objective, Solved)) return false;
		const auto* State = Instance.GetSubsystem<UQuestStateSubsystem>();
		const auto& Recorded = State->GetAllEntries();
		if (bControl) return TestTrue(TEXT("Both deactivation routes start without cancellation"),
			Observer->Starts == 2 && Recorded.Contains(A) && Recorded.Contains(B));
		bool bValid = TestTrue(TEXT("The external callback ends the root"), bEnded);
		auto* ActiveSource = USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(&World, SourceTag);
		if (bRestart)
		{
			bValid &= TestTrue(TEXT("A replacement run retains its own active objective"),
				ActiveSource && ActiveSource != Objective && !ActiveSource->HasCompleted());
		}
		else bValid &= TestNull(TEXT("The ended run has no active source objective"), ActiveSource);
		if (bDeactivateFanOut)
		{
			bValid &= TestTrue(TEXT("Exactly the first successor left a Started event and at most its own Entry"),
				Observer->Starts == 1 && !(Recorded.Contains(A) && Recorded.Contains(B)));
			bValid &= TestTrue(TEXT("Both target objectives are absent after End"),
				!USimpleQuestBlueprintLibrary::IsQuestLive(&World, A) && !USimpleQuestBlueprintLibrary::IsQuestLive(&World, B));
		}
		else bValid &= TestTrue(TEXT("No later successor restarts the ended run"), !Recorded.Contains(A) && !Recorded.Contains(B));
		if (bInterrupt) bValid &= TestEqual(TEXT("The old objective is interrupted only once"), Probe->Interruptions, 1);
		if (bFromEndedEvent)
			bValid &= TestEqual(TEXT("End keeps a prior resolution and Reset clears it"), State->GetResolutionCount(SourceTag), bReset ? 0 : 1);
		return bValid;
	});
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestRunStopsDuringFanOut_Completion, FQuestRunStopsDuringFanOut, "SimpleQuest.GraphEditor.EndRunStopsFanOut.Completion", QuestGraphEditingTests::Flags)
bool FQuestRunStopsDuringFanOut_Completion::RunTest(const FString&)
{
	return RunVariant(TEXT("Completion"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestRunStopsDuringFanOut_DeactivatedFanOut, FQuestRunStopsDuringFanOut, "SimpleQuest.GraphEditor.EndRunStopsFanOut.DeactivatedFanOut", QuestGraphEditingTests::Flags)
bool FQuestRunStopsDuringFanOut_DeactivatedFanOut::RunTest(const FString&)
{
	return RunVariant(TEXT("DeactivatedFanOut"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestRunStopsDuringFanOut_DeactivatedFanOutControl, FQuestRunStopsDuringFanOut, "SimpleQuest.GraphEditor.EndRunStopsFanOut.DeactivatedFanOutControl", QuestGraphEditingTests::Flags)
bool FQuestRunStopsDuringFanOut_DeactivatedFanOutControl::RunTest(const FString&)
{
	return RunVariant(TEXT("DeactivatedFanOutControl"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestRunStopsDuringFanOut_DeactivatedFanOutFromRoot, FQuestRunStopsDuringFanOut, "SimpleQuest.GraphEditor.EndRunStopsFanOut.DeactivatedFanOutFromRoot", QuestGraphEditingTests::Flags)
bool FQuestRunStopsDuringFanOut_DeactivatedFanOutFromRoot::RunTest(const FString&)
{
	return RunVariant(TEXT("DeactivatedFanOutFromRoot"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestRunStopsDuringFanOut_DuringObjectiveDeactivation, FQuestRunStopsDuringFanOut, "SimpleQuest.GraphEditor.EndRunStopsFanOut.DuringObjectiveDeactivation", QuestGraphEditingTests::Flags)
bool FQuestRunStopsDuringFanOut_DuringObjectiveDeactivation::RunTest(const FString&)
{
	return RunVariant(TEXT("DuringObjectiveDeactivation"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestRunStopsDuringFanOut_EndWithEnd, FQuestRunStopsDuringFanOut, "SimpleQuest.GraphEditor.EndRunStopsFanOut.EndWithEnd", QuestGraphEditingTests::Flags)
bool FQuestRunStopsDuringFanOut_EndWithEnd::RunTest(const FString&)
{
	return RunVariant(TEXT("EndWithEnd"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestRunStopsDuringFanOut_EndWithRestart, FQuestRunStopsDuringFanOut, "SimpleQuest.GraphEditor.EndRunStopsFanOut.EndWithRestart", QuestGraphEditingTests::Flags)
bool FQuestRunStopsDuringFanOut_EndWithRestart::RunTest(const FString&)
{
	return RunVariant(TEXT("EndWithRestart"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestRunStopsDuringFanOut_EndedEvent, FQuestRunStopsDuringFanOut, "SimpleQuest.GraphEditor.EndRunStopsFanOut.EndedEvent", QuestGraphEditingTests::Flags)
bool FQuestRunStopsDuringFanOut_EndedEvent::RunTest(const FString&)
{
	return RunVariant(TEXT("EndedEvent"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestRunStopsDuringFanOut_Forward, FQuestRunStopsDuringFanOut, "SimpleQuest.GraphEditor.EndRunStopsFanOut.Forward", QuestGraphEditingTests::Flags)
bool FQuestRunStopsDuringFanOut_Forward::RunTest(const FString&)
{
	return RunVariant(TEXT("Forward"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestRunStopsDuringFanOut_InterruptWithEnd, FQuestRunStopsDuringFanOut, "SimpleQuest.GraphEditor.EndRunStopsFanOut.InterruptWithEnd", QuestGraphEditingTests::Flags)
bool FQuestRunStopsDuringFanOut_InterruptWithEnd::RunTest(const FString&)
{
	return RunVariant(TEXT("InterruptWithEnd"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestRunStopsDuringFanOut_InterruptWithRestart, FQuestRunStopsDuringFanOut, "SimpleQuest.GraphEditor.EndRunStopsFanOut.InterruptWithRestart", QuestGraphEditingTests::Flags)
bool FQuestRunStopsDuringFanOut_InterruptWithRestart::RunTest(const FString&)
{
	return RunVariant(TEXT("InterruptWithRestart"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestRunStopsDuringFanOut_ResetDuringObjectiveDeactivation, FQuestRunStopsDuringFanOut, "SimpleQuest.GraphEditor.EndRunStopsFanOut.ResetDuringObjectiveDeactivation", QuestGraphEditingTests::Flags)
bool FQuestRunStopsDuringFanOut_ResetDuringObjectiveDeactivation::RunTest(const FString&)
{
	return RunVariant(TEXT("ResetDuringObjectiveDeactivation"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestRunStopsDuringFanOut_ResetFromEndedEvent, FQuestRunStopsDuringFanOut, "SimpleQuest.GraphEditor.EndRunStopsFanOut.ResetFromEndedEvent", QuestGraphEditingTests::Flags)
bool FQuestRunStopsDuringFanOut_ResetFromEndedEvent::RunTest(const FString&)
{
	return RunVariant(TEXT("ResetFromEndedEvent"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestRunStopsDuringFanOut_RestartDuringObjectiveDeactivation, FQuestRunStopsDuringFanOut, "SimpleQuest.GraphEditor.EndRunStopsFanOut.RestartDuringObjectiveDeactivation", QuestGraphEditingTests::Flags)
bool FQuestRunStopsDuringFanOut_RestartDuringObjectiveDeactivation::RunTest(const FString&)
{
	return RunVariant(TEXT("RestartDuringObjectiveDeactivation"));
}

class FQuestCancelledAtRegistration : public FAutomationTestBase
{
public:
	using FAutomationTestBase::FAutomationTestBase;
	bool RunVariant(const FString& Scenario);
};

bool FQuestCancelledAtRegistration::RunVariant(const FString& Scenario)
{
	using namespace QuestGraphEditingTests;
	FCompileFixture Fixture(*NewPackageName());
	Fixture.Graph->SetQuestlineID(TEXT("CancelRegistration_") + FGuid::NewGuid().ToString(EGuidFormats::Digits));
	auto* Root = Fixture.Graph->QuestlineEdGraph.Get();
	TArray<UQuestlineNode_Entry*> Entries;
	Root->GetNodesOfClass(Entries);
	if (Entries.Num() != 1) return false;
	auto* Step = AddNode<UQuestlineNode_Step>(*Root);
	Step->NodeLabel = FText::FromString(TEXT("Work"));
	Step->ObjectiveClass = UCountingQuestObjective::StaticClass();
	if (!Root->GetSchema()->TryCreateConnection(Entries[0]->FindPin(TEXT("Entered"), EGPD_Output), Step->FindPin(TEXT("Activate"), EGPD_Input)))
		return false;
	FQuestlineGraphCompiler Compiler;
	if (!Compiler.Compile(Fixture.Graph)) return false;
	const auto RootTag = Fixture.Graph->GetIdentityTag();
	const auto WorkTag = FGameplayTag::RequestGameplayTag(FName(RootTag.ToString() + TEXT(".Work")));
	return WithEntryTestWorld(*this, [&](UGameInstance& Instance, UWorld& World)
	{
		auto* State = Instance.GetSubsystem<UQuestStateSubsystem>();
		bool bCancelled = false;
		auto Handle = State->OnAnyRegistryChanged.AddLambda([&]
		{
			const auto* Work = State->GetAllKnownQuests().Find(WorkTag);
			if (bCancelled || !Work || !Work->bHasNodeInstance) return;
			bCancelled = true;
			if (Scenario == TEXT("Reset")) USimpleQuestBlueprintLibrary::ResetQuestState(&World);
			else USimpleQuestBlueprintLibrary::EndQuestlineRun(&World, Fixture.Graph);
		});
		ON_SCOPE_EXIT { State->OnAnyRegistryChanged.Remove(Handle); };

		TStrongObjectPtr<UQuestEditingStartObserver> Observer(NewObject<UQuestEditingStartObserver>());
		bool bRootStarted = false;
		Observer->FirstStart = [&] { bRootStarted = true; };
		auto* Signals = Instance.GetSubsystem<USignalSubsystem>();
		Signals->SubscribeMessage(RootTag, Observer.Get(), &UQuestEditingStartObserver::Observe, FSignalRoutingDefaults::ExactOnly);
		USimpleQuestBlueprintLibrary::StartQuestline(&World, Fixture.Graph);
		bool bValid = TestTrue(TEXT("The callback cancelled the request during initial registration"), bCancelled);
		bValid &= TestFalse(TEXT("The cancelled request never published Started"), bRootStarted);
		bValid &= TestFalse(TEXT("The cancelled request never recorded Entry"), State->GetAllEntries().Contains(WorkTag));
		bValid &= TestNull(TEXT("The cancelled request never created an objective"),
			USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(&World, WorkTag));

		USimpleQuestBlueprintLibrary::StartQuestline(&World, Fixture.Graph);
		bValid &= TestTrue(TEXT("A later explicit start remains possible"), bRootStarted
			&& USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(&World, WorkTag) != nullptr);
		return bValid;
	});
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestCancelledAtRegistration_End, FQuestCancelledAtRegistration, "SimpleQuest.GraphEditor.CancelDuringRegistration.End", QuestGraphEditingTests::Flags)
bool FQuestCancelledAtRegistration_End::RunTest(const FString&)
{
	return RunVariant(TEXT("End"));
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FQuestCancelledAtRegistration_Reset, FQuestCancelledAtRegistration, "SimpleQuest.GraphEditor.CancelDuringRegistration.Reset", QuestGraphEditingTests::Flags)
bool FQuestCancelledAtRegistration_Reset::RunTest(const FString&)
{
	return RunVariant(TEXT("Reset"));
}

#endif

// SPDX-License-Identifier: MIT

#if WITH_DEV_AUTOMATION_TESTS

#include "Tests/QuestGraphFixture.h"
#include "Tests/QuestEditingTestNode.h"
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
#include "Tests/QuestEditorCommandTestSupport.h"
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestImportRetainsCopiedRoute, "SimpleQuest.GraphEditor.ImportRetainsCopiedRoute",
	QuestGraphEditingTests::Flags)
bool FQuestImportRetainsCopiedRoute::RunTest(const FString&)
{
	using namespace QuestGraphEditingTests;
	const FString PackageName = NewPackageName();
	FCompileFixture Fixture(*PackageName), Target(*NewPackageName());
	for (UQuestlineGraph* Asset : { Fixture.Graph, Target.Graph })
	{
		Asset->SetQuestlineID(TEXT("SQ_Import_") + FGuid::NewGuid().ToString(EGuidFormats::Digits));
		TArray<UQuestlineNode_Step*> RootSteps;
		Asset->QuestlineEdGraph->GetNodesOfClass(RootSteps);
		RootSteps[0]->QuestGuid = FGuid::NewGuid();
		RootSteps[0]->NodeLabel = FText::FromString(TEXT("Source"));
	}
	auto GetEntry = [](UEdGraph* Graph)
	{
		TArray<UQuestlineNode_Entry*> Entries;
		Graph->GetNodesOfClass(Entries);
		return Entries.Num() == 1 ? Entries[0] : nullptr;
	};
	auto Wire = [](UEdGraphNode& From, FName Out, UEdGraphNode& To)
	{
		return From.GetGraph()->GetSchema()->TryCreateConnection(From.FindPinChecked(Out), To.FindPinChecked(TEXT("Activate")));
	};

	auto* Root = Fixture.Graph->QuestlineEdGraph.Get();
	TArray<UQuestlineNode_Step*> Steps;
	Root->GetNodesOfClass(Steps);
	auto* Source = Steps[0];
	auto* Quest = AddNode<UQuestlineNode_Quest>(*Root);
	Quest->NodeLabel = FText::FromString(TEXT("Branch"));
	auto* OriginalEntry = GetEntry(Quest->GetInnerGraph());
	auto* Destination = AddNode<UQuestlineNode_Step>(*Quest->GetInnerGraph());
	Destination->ObjectiveClass = UCountingQuestObjective::StaticClass();
	Destination->NodeLabel = FText::FromString(TEXT("Target"));
	if (!TestTrue(TEXT("Original source can activate its quest"), Wire(*GetEntry(Root), TEXT("Entered"), *Source)
		&& Wire(*Source, TEXT("Any Outcome"), *Quest))) return false;
	OriginalEntry->ImportOutcomePinsFromParent();
	UEdGraphPin* OriginalPin = OriginalEntry->FindPin(TEXT("Any (Source)"), EGPD_Output);
	if (!TestTrue(TEXT("Import and wire the original Entry"), OriginalPin && Wire(*OriginalEntry, OriginalPin->PinName, *Destination))) return false;

	auto* Editors = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
	Editors->OpenEditorForAsset(Fixture.Graph);
	Editors->OpenEditorForAsset(Target.Graph);
	ON_SCOPE_EXIT { Editors->CloseAllEditorsForAsset(Fixture.Graph); Editors->CloseAllEditorsForAsset(Target.Graph); };
	FString Clipboard;
	FPlatformApplicationMisc::ClipboardPaste(Clipboard);
	ON_SCOPE_EXIT { FPlatformApplicationMisc::ClipboardCopy(*Clipboard); };
	auto View = SGraphEditor::FindGraphEditorForGraph(Root);
	auto TargetView = SGraphEditor::FindGraphEditorForGraph(Target.Graph->QuestlineEdGraph);
	if (!TestTrue(TEXT("Both quest editors provide live views"), View && TargetView)) return false;

	auto CheckCopy = [&](SGraphEditor& Editor, bool bUndoRedo)
	{
		UQuestlineNode_Step* CopiedSource = nullptr;
		UQuestlineNode_Quest* CopiedQuest = nullptr;
		for (UObject* Object : Editor.GetSelectedNodes())
		{
			if (auto* Step = Cast<UQuestlineNode_Step>(Object)) CopiedSource = Step;
			if (auto* Q = Cast<UQuestlineNode_Quest>(Object)) CopiedQuest = Q;
		}
		if (!TestTrue(TEXT("The pair was copied and the source was relabeled"),
			CopiedSource && CopiedSource != Source && CopiedSource->NodeLabel.ToString() == TEXT("Source_1")
			&& CopiedQuest && CopiedQuest != Quest)) return false;

		auto* Entry = GetEntry(CopiedQuest->GetInnerGraph());
		auto* Before = Entry ? Entry->FindPin(TEXT("Any (Source)"), EGPD_Output) : nullptr;
		if (!TestTrue(TEXT("The copied Entry initially has a live wire"), Before && Before->LinkedTo.Num() == 1)) return false;
		TestTrue(TEXT("The copied Entry listens to its copied source"), Entry->IncomingSignals.Num() == 1
			&& Entry->IncomingSignals[0].SourceNodeGuid == CopiedSource->QuestGuid);
		const FGuid PinId = Before->PinId;
		const FGuid DestinationId = Before->LinkedTo[0]->PinId;

		auto CheckWire = [&](FName Name)
		{
			const UEdGraphPin* Pin = Entry->FindPin(Name, EGPD_Output);
			TestTrue(TEXT("The same active pin retains the same wire on both ends"),
				Pin && !Pin->bOrphanedPin && Pin->PinId == PinId && Pin->LinkedTo.Num() == 1
				&& Pin->LinkedTo[0]->PinId == DestinationId && Pin->LinkedTo[0]->LinkedTo.Contains(Pin));
		};

		Entry->ImportOutcomePinsFromParent();
		CheckWire(TEXT("Any (Source_1)"));
		if (bUndoRedo)
		{
			TestTrue(TEXT("One undo restores the old label and wiring"), GEditor->UndoTransaction());
			CheckWire(TEXT("Any (Source)"));
			TestTrue(TEXT("One redo restores the new label and wiring"), GEditor->RedoTransaction());
			CheckWire(TEXT("Any (Source_1)"));
		}
		Entry->ImportOutcomePinsFromParent();
		CheckWire(TEXT("Any (Source_1)"));
		TestFalse(TEXT("The old output was not left orphaned"), Entry->HasStalePins());
		return TestTrue(TEXT("The copied source can start at the top-level Entry"),
			Wire(*GetEntry(Editor.GetCurrentGraph()), TEXT("Entered"), *CopiedSource));
	};

	FocusView(*View);
	View->ClearSelectionSet();
	View->SetNodeSelection(Source, true);
	View->SetNodeSelection(Quest, true);
	if (!TestTrue(TEXT("Ctrl+D handled"), Press(*View, EKeys::D, true)) || !CheckCopy(*View, true)) return false;
	FocusView(*TargetView);
	if (!TestTrue(TEXT("Paste into another graph with the same source label"), Press(*TargetView, EKeys::V, true))
		|| !CheckCopy(*TargetView, false)) return false;

	FQuestlineGraphCompiler Compiler;
	if (!TestTrue(TEXT("Compile the original and duplicated routes"), Compiler.Compile(Fixture.Graph))
		|| !TestTrue(TEXT("Compile the routes pasted into another asset"), Compiler.Compile(Target.Graph))) return false;
	const FName PastedQuestTag(*(FString(TEXT("SimpleQuest.Questline.")) + Target.Graph->GetQuestlineID() + TEXT(".Branch")));
	const UQuest* PastedQuest = Cast<UQuest>(Target.Graph->GetCompiledNodes().FindRef(PastedQuestTag).Get());
	const FQuestEntryRouteList* PastedRoutes = PastedQuest ? PastedQuest->GetEntryStepTagsByPath().Find(NAME_None) : nullptr;
	TestTrue(TEXT("The pasted quest keeps one source-qualified destination"), PastedRoutes && PastedRoutes->Destinations.Num() == 1);

	const FString Filename = FPackageName::LongPackageNameToFilename(PackageName, FPackageName::GetAssetPackageExtension());
	IFileManager::Get().MakeDirectory(*FPaths::GetPath(Filename), true);
	UPackage* ReadPackage = CreatePackage(*NewPackageName());
	ON_SCOPE_EXIT
	{
		ResetLoaders(ReadPackage);
		ResetLoaders(Fixture.Package);
		FAssetRegistryModule::PackageDeleted(Fixture.Package);
		FAssetRegistryModule::PackageDeleted(ReadPackage);
		IFileManager::Get().Delete(*Filename);
		IFileManager::Get().DeleteDirectory(*FPaths::GetPath(Filename));
	};
	FSavePackageArgs Args;
	Args.TopLevelFlags = RF_Public | RF_Standalone;
	if (!TestTrue(TEXT("Write the compiled copy to disk"), UPackage::SavePackage(Fixture.Package, Fixture.Graph, *Filename, Args))) return false;
	Editors->CloseAllEditorsForAsset(Fixture.Graph);
	View.Reset();

	FLinkerInstancingContext Remap;
	Remap.AddPackageMapping(Fixture.Package->GetFName(), ReadPackage->GetFName());
	UPackage* Loaded = LoadPackage(ReadPackage, *PackageName, LOAD_None, nullptr, &Remap);
	auto* Reopened = Loaded ? FindObjectFast<UQuestlineGraph>(Loaded, Fixture.Graph->GetFName()) : nullptr;
	if (!TestTrue(TEXT("Reload the saved copy independently of the editor"), Reopened && Reopened != Fixture.Graph)) return false;
	ON_SCOPE_EXIT { Reopened->Rename(nullptr, GetTransientPackage(), REN_DontCreateRedirectors | REN_DoNotDirty | REN_NonTransactional); };

	const QuestTestFixtures::FQuestWorld Game;
	UWorld* World = Game.World;
	if (!TestNotNull(TEXT("Runtime has a world"), World)) return false;

	const FString Prefix = TEXT("SimpleQuest.Questline.") + Reopened->GetQuestlineID() + TEXT(".");
	auto Active = [&](const TCHAR* Leaf)
	{
		const FGameplayTag Tag = FGameplayTag::RequestGameplayTag(FName(*(Prefix + Leaf)), false);
		return Tag.IsValid() ? USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(World, Tag) : nullptr;
	};
	USimpleQuestBlueprintLibrary::StartQuestline(World, Reopened);
	auto* CopyObjective = Cast<UCountingQuestObjective>(Active(TEXT("Source_1")));
	auto* OriginalObjective = Cast<UCountingQuestObjective>(Active(TEXT("Source")));
	if (!TestTrue(TEXT("Both sources activate before either destination"), CopyObjective && OriginalObjective
		&& !Active(TEXT("Branch.Target")) && !Active(TEXT("Branch_1.Target")))) return false;
	const FGameplayTag Outcome = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"), false);
	if (!TestTrue(TEXT("The Blueprint completion action and test outcome are available"),
		Outcome.IsValid() && QuestTestFixtures::CompleteInstance(CopyObjective, Outcome))) return false;
	TestTrue(TEXT("Completing the copied source starts only the copied destination"),
		Active(TEXT("Branch_1.Target")) && !Active(TEXT("Branch.Target")));
	if (!QuestTestFixtures::CompleteInstance(OriginalObjective, Outcome)) return false;
	TestTrue(TEXT("Completing the original source starts its own destination"),
		Active(TEXT("Branch.Target")) != nullptr);
	return true;
}

#endif

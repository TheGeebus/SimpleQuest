// SPDX-License-Identifier: MIT

#if WITH_DEV_AUTOMATION_TESTS

#include "Tests/QuestGraphFixture.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "EdGraphNode_Comment.h"
#include "Editor.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/MultiBox/MultiBox.h"
#include "GraphEditor.h"
#include "HAL/FileManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "SGraphPanel.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "ToolMenu.h"
#include "Widgets/SWindow.h"
#include "UObject/Linker.h"
#include "UObject/LinkerInstancingContext.h"
#include "UObject/SavePackage.h"

namespace QuestGraphEditingTests
{
	using QuestTestFixtures::FCompileFixture;
	constexpr auto Flags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	FString NewPackageName()
	{
		return TEXT("/Temp/Automation/SimpleQuest/") + FGuid::NewGuid().ToString() + TEXT("/QL_CompileFixture");
	}

	TArray<UEdGraphNode_Comment*> Comments(UEdGraph* Graph)
	{
		TArray<UEdGraphNode_Comment*> Result;
		Graph->GetNodesOfClass(Result);
		return Result;
	}

	bool HasLink(const UEdGraph* Graph, const FGuid& From, const FGuid& To)
	{
		TArray<UQuestlineNode_Step*> Steps;
		Graph->GetNodesOfClass(Steps);
		for (const auto* Step : Steps)
		{
			if (Step->NodeGuid != From) continue;
			if (const auto* Pin = Step->FindPin(TEXT("Any Outcome")))
			{
				for (const UEdGraphPin* Linked : Pin->LinkedTo)
					if (Linked->PinName == TEXT("Activate") && Linked->GetOwningNode()->NodeGuid == To) return true;
			}
		}
		return false;
	}

	// Dispatch the action from the menu opened by the graph itself. An independently generated
	// menu could contain the right action even if the editor showed the user a different one.
	bool ExecuteSelectionMenu(SGraphEditor& View, UEdGraphNode* Node)
	{
		auto* Panel = View.GetGraphPanel();
		Panel->SummonContextMenu(FVector2f::ZeroVector, FVector2f::ZeroVector, Node, nullptr, {});
		ON_SCOPE_EXIT { Panel->DismissContextMenu(); };

		TArray<TSharedRef<SWindow>> Windows;
		FSlateApplication::Get().GetAllVisibleWindowsOrdered(Windows);
		TArray<TSharedRef<SWidget>> Widgets(Windows);
		while (!Widgets.IsEmpty())
		{
			const TSharedRef<SWidget> Widget = Widgets.Pop(EAllowShrinking::No);
			if (!Widget->GetVisibility().IsVisible()) continue;
			if (Widget->GetType() == TEXT("SMultiBoxWidget"))
			{
				const auto Box = StaticCastSharedRef<SMultiBoxWidget>(Widget)->GetMultiBox();
				const auto* Menu = Cast<UToolMenu>(Box->GetToolMenu());
				const auto* Context = Menu ? Menu->FindContext<UGraphNodeContextMenuContext>() : nullptr;
				if (Context && Context->Node == Node)
				{
					for (const auto& Block : Box->GetBlocks())
						if (Block->GetExtensionHook() == TEXT("MultiCommentDesc")) return Block->GetDirectActions().Execute();
					return false;
				}
			}
			FChildren* Children = Widget->GetChildren();
			for (int32 Index = 0; Children && Index < Children->Num(); ++Index)
				Widgets.Add(Children->GetChildAt(Index));
		}
		return false;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestGraphSelectionContext, "SimpleQuest.GraphEditor.SelectionIsPerGraph", QuestGraphEditingTests::Flags)
bool FQuestGraphSelectionContext::RunTest(const FString& Parameters)
{
	using namespace QuestGraphEditingTests;
	FCompileFixture First(*NewPackageName()), Second(*NewPackageName());
	UEdGraph* A = First.Graph->QuestlineEdGraph;
	UEdGraph* B = Second.Graph->QuestlineEdGraph;
	const TSharedRef<SGraphEditor> ViewA = SNew(SGraphEditor).GraphToEdit(A);
	const TSharedRef<SGraphEditor> ViewB = SNew(SGraphEditor).GraphToEdit(B);
	const UEdGraphSchema* Schema = A->GetSchema();

	TestEqual(TEXT("Empty selection"), Schema->GetNodeSelectionCount(A), 0);
	ViewA->SetNodeSelection(A->Nodes[0], true);
	ViewB->SetNodeSelection(B->Nodes[0], true);
	ViewB->SetNodeSelection(B->Nodes[1], true);
	TestEqual(TEXT("A retains its one selected node"), Schema->GetNodeSelectionCount(A), 1);
	TestEqual(TEXT("B has two selected nodes"), Schema->GetNodeSelectionCount(B), 2);
	ViewA->ClearSelectionSet();
	TestEqual(TEXT("Clearing A clears its selection"), Schema->GetNodeSelectionCount(A), 0);
	TestEqual(TEXT("Clearing A leaves B selected"), Schema->GetNodeSelectionCount(B), 2);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestGraphCommentEditing, "SimpleQuest.GraphEditor.CommentFromSelection", QuestGraphEditingTests::Flags)
bool FQuestGraphCommentEditing::RunTest(const FString& Parameters)
{
	using namespace QuestGraphEditingTests;
	const FString PackageName = NewPackageName();
	FCompileFixture Fixture(*PackageName);
	UEdGraph* Graph = Fixture.Graph->QuestlineEdGraph;
	TArray<UQuestlineNode_Step*> Steps;
	Graph->GetNodesOfClass(Steps);
	if (!TestEqual(TEXT("Two quest steps"), Steps.Num(), 2)) return false;
	Steps[0]->NodePosX = 128;
	Steps[1]->NodePosX = 800;
	Steps[1]->NodePosY = 384;
	const FGuid FirstId = Steps[0]->NodeGuid, SecondId = Steps[1]->NodeGuid;
	if (!TestTrue(TEXT("Fixture steps connect"), Graph->GetSchema()->TryCreateConnection(
		Steps[0]->FindPinChecked(TEXT("Any Outcome")), Steps[1]->FindPinChecked(TEXT("Activate"))))) return false;

	UAssetEditorSubsystem* Assets = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
	if (!TestTrue(TEXT("Open the questline asset editor"), Assets->OpenEditorForAsset(Fixture.Graph))) return false;
	ON_SCOPE_EXIT { Assets->CloseAllEditorsForAsset(Fixture.Graph); };
	TSharedPtr<SGraphEditor> View = SGraphEditor::FindGraphEditorForGraph(Graph);
	if (!TestTrue(TEXT("The asset opened its graph"), View.IsValid())) return false;
	auto SelectSteps = [&]()
	{
		View->GetGraphPanel()->Update();
		View->SlatePrepass(1.0f);
		View->ClearSelectionSet();
		for (auto* Step : Steps) View->SetNodeSelection(Step, true);
	};
	SelectSteps();
	FSlateRect Bounds;
	if (!TestTrue(TEXT("Selection has bounds"), View->GetBoundsForSelectedNodes(Bounds, 0.0f))) return false;
	auto CheckFrame = [&](const UEdGraphNode_Comment* Comment)
	{
		TestTrue(TEXT("Frame encloses both steps"), Comment->NodePosX <= Bounds.Left && Comment->NodePosY <= Bounds.Top
			&& Comment->NodePosX + Comment->NodeWidth >= Bounds.Right && Comment->NodePosY + Comment->NodeHeight >= Bounds.Bottom);
	};

	if (!TestTrue(TEXT("Native Create Comment from Selection is available and executes"), ExecuteSelectionMenu(*View, Steps[0]))) return false;
	auto Frames = Comments(Graph);
	if (!TestEqual(TEXT("Menu created one frame"), Frames.Num(), 1)) return false;
	CheckFrame(Frames[0]);
	const FGuid MenuFrameId = Frames[0]->NodeGuid;
	TestTrue(TEXT("Undo frame"), GEditor->UndoTransaction());
	TestEqual(TEXT("Undo removed the frame"), Comments(Graph).Num(), 0);
	TestTrue(TEXT("Undo preserved the quest link"), HasLink(Graph, FirstId, SecondId));
	TestTrue(TEXT("Redo frame"), GEditor->RedoTransaction());
	Frames = Comments(Graph);
	if (!TestEqual(TEXT("Redo restored one frame"), Frames.Num(), 1)) return false;
	TestEqual(TEXT("Redo restored the same frame"), Frames[0]->NodeGuid, MenuFrameId);
	SelectSteps();

	auto& Slate = FSlateApplication::Get();
	Slate.SetKeyboardFocus(View->GetGraphPanel()->AsShared());
	const FKeyEvent Key(EKeys::C, FModifierKeysState(), 0, false, 0, 0);
	const bool bHandled = Slate.ProcessKeyDownEvent(Key);
	Slate.ProcessKeyUpEvent(Key);
	if (!TestTrue(TEXT("C reached the graph editor"), bHandled)) return false;
	Frames = Comments(Graph);
	if (!TestEqual(TEXT("C added exactly one more frame"), Frames.Num(), 2)) return false;
	for (const auto* Frame : Frames) CheckFrame(Frame);

	const FString Filename = FPackageName::LongPackageNameToFilename(PackageName, FPackageName::GetAssetPackageExtension());
	IFileManager::Get().MakeDirectory(*FPaths::GetPath(Filename), true);
	UPackage* ReadPackage = CreatePackage(*NewPackageName());
	ON_SCOPE_EXIT
	{
		ResetLoaders(ReadPackage);
		ResetLoaders(Fixture.Package);
		IFileManager::Get().Delete(*Filename);
		FAssetRegistryModule::PackageDeleted(Fixture.Package);
		IFileManager::Get().DeleteDirectory(*FPaths::GetPath(Filename), false, false);
	};
	FSavePackageArgs Args;
	Args.TopLevelFlags = RF_Public | RF_Standalone;
	if (!TestTrue(TEXT("Save the edited asset"), UPackage::SavePackage(Fixture.Package, Fixture.Graph, *Filename, Args))) return false;
	Assets->CloseAllEditorsForAsset(Fixture.Graph);
	View.Reset();

	// Load from disk under a fresh package name so looking up the already-open UObject cannot pass.
	FLinkerInstancingContext Instancing;
	Instancing.AddPackageMapping(Fixture.Package->GetFName(), ReadPackage->GetFName());
	UPackage* Loaded = LoadPackage(ReadPackage, *PackageName, LOAD_None, nullptr, &Instancing);
	UQuestlineGraph* Reopened = Loaded ? FindObjectFast<UQuestlineGraph>(Loaded, Fixture.Graph->GetFName()) : nullptr;
	if (!TestTrue(TEXT("Reopened an independent asset from disk"), Reopened && Reopened != Fixture.Graph)) return false;
	ON_SCOPE_EXIT
	{
		Assets->CloseAllEditorsForAsset(Reopened);
		// The compile fixture retires the original graph. Its separately loaded copy must be retired too.
		Reopened->Rename(nullptr, GetTransientPackage(), REN_DontCreateRedirectors | REN_DoNotDirty | REN_NonTransactional);
	};
	if (!TestTrue(TEXT("Open the saved graph in the editor"), Assets->OpenEditorForAsset(Reopened))) return false;
	Frames = Comments(Reopened->QuestlineEdGraph);
	TestEqual(TEXT("Both frames persisted"), Frames.Num(), 2);
	for (const auto* Frame : Frames) CheckFrame(Frame);
	TestTrue(TEXT("Quest link persisted"), HasLink(Reopened->QuestlineEdGraph, FirstId, SecondId));
	return true;
}

#endif

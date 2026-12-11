// SPDX-License-Identifier: MIT

#if WITH_DEV_AUTOMATION_TESTS

#include "Tests/QuestGraphFixture.h"
#include "Tests/QuestEditingTestNode.h"
#include "EdGraphSchema_K2.h"
#include "Engine/Blueprint.h"
#include "Framework/Commands/GenericCommands.h"
#include "Framework/Commands/InputBindingManager.h"
#include "GraphEditorActions.h"
#include "HAL/PlatformApplicationMisc.h"
#include "K2Node_IfThenElse.h"
#include "NativeGameplayTags.h"
#include "Resolver/QuestInPlacePlan.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Misc/EngineVersionComparison.h"
#include "Nodes/QuestlineNode_Quest.h"
#include "Nodes/QuestlineNode_Entry.h"
#include "Nodes/Utility/QuestlineNode_AddFact.h"
#include "Nodes/QuestlineNode_Exit.h"
#include "Nodes/QuestlineNode_LinkedQuestline.h"
#include "Nodes/Prerequisites/QuestlineNode_PrerequisiteAnd.h"
#include "Nodes/Prerequisites/QuestlineNode_PrerequisiteOr.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetToolsModule.h"
#include "IAssetTools.h"
#include "BlueprintFunctionLibs/SimpleQuestBlueprintLibrary.h"
#include "DetailLayoutBuilder.h"
#include "EdGraphNode_Comment.h"
#include "Editor.h"
#include "Engine/Engine.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/MultiBox/MultiBox.h"
#include "GraphEditor.h"
#include "HAL/FileManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "IDetailCustomization.h"
#include "IDetailsView.h"
#include "PropertyEditorModule.h"
#include "PropertyHandle.h"
#include "SGraphPanel.h"
#include "SGraphNode.h"
#include "SGraphPin.h"
#include "ScopedTransaction.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Subsystems/QuestStateSubsystem.h"
#include "ToolMenu.h"
#include "ToolMenus.h"
#include "Toolkit/QuestlineGraphEditor.h"
#include "Widgets/SWindow.h"
#include "UObject/Linker.h"
#include "UObject/LinkerInstancingContext.h"
#include "UObject/SavePackage.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/StructOnScope.h"
#include "Quests/Quest.h"
#include "Utilities/QuestlineGraphCompiler.h"

UE_DEFINE_GAMEPLAY_TAG_STATIC(TAG_TestEntryOutcome, "SimpleQuest.Outcome.Entered");
UE_DEFINE_GAMEPLAY_TAG_STATIC(TAG_TestDeactivatedOutcome, "SimpleQuest.Outcome.Deactivated");

namespace QuestGraphEditingTests
{
	using QuestTestFixtures::FCompileFixture;
	constexpr auto Flags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	FString NewPackageName()
	{
		return TEXT("/Temp/Automation/SimpleQuest/") + FGuid::NewGuid().ToString() + TEXT("/QL_CompileFixture");
	}

	template <typename T>
	T* AddNode(UEdGraph& Graph)
	{
		FGraphNodeCreator<T> Creator(Graph);
		T* Node = Creator.CreateNode();
		Creator.Finalize();
		return Node;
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
	void FocusView(SGraphEditor& View)
	{
		UObject* Owner = View.GetCurrentGraph()->GetOuter();
		GEditor->GetEditorSubsystem<UAssetEditorSubsystem>()->FindEditorForAsset(Owner, true);
		FSlateApplication::Get().Tick();
		FSlateApplication::Get().SetKeyboardFocus(View.GetGraphPanel()->AsShared());
	}

	bool VisitMenu(SGraphEditor& View, UEdGraphNode* Node, UEdGraphPin* Pin,
		TFunctionRef<bool(const FMultiBox&)> Visit)
	{
		auto* Panel = View.GetGraphPanel();
		Panel->SummonContextMenu(Panel->GetCachedGeometry().LocalToAbsolute(FVector2f(72, 72)), FVector2f(72, 72), Node, Pin, {});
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
				if (Context && Context->Graph == View.GetCurrentGraph() && Context->Node == Node && Context->Pin == Pin)
					return Visit(*Box);
			}
			FChildren* Children = Widget->GetChildren();
			for (int32 Index = 0; Children && Index < Children->Num(); ++Index)
				Widgets.Add(Children->GetChildAt(Index));
		}
		return false;
	}

	bool ExecuteSelectionMenu(SGraphEditor& View, UEdGraphNode* Node)
	{
		return VisitMenu(View, Node, nullptr, [](const FMultiBox& Box)
		{
			for (const auto& Block : Box.GetBlocks())
				if (Block->GetExtensionHook() == TEXT("MultiCommentDesc")) return Block->GetDirectActions().Execute();
			return false;
		});
	}

	bool Press(SGraphEditor& View, FKey Key, bool bControl = false)
	{
		auto& Slate = FSlateApplication::Get();
		Slate.SetKeyboardFocus(View.GetGraphPanel()->AsShared());
		const FModifierKeysState Mods(false, false, bControl, false, false, false, false, false, false);
		const FKeyEvent Event(Key, Mods, 0, false, 0, 0);
		const bool bHandled = Slate.ProcessKeyDownEvent(Event);
		Slate.ProcessKeyUpEvent(Event);
		return bHandled;
	}

	struct FMenuSnapshot
	{
		TMap<FName, bool> Items;
		TSharedPtr<const FUICommandList> Commands;

		bool Read(SGraphEditor& View, UEdGraphNode* Node, UEdGraphPin* Pin = nullptr)
		{
			return VisitMenu(View, Node, Pin, [this](const FMultiBox& Box)
			{
				const auto* Menu = CastChecked<UToolMenu>(Box.GetToolMenu());
				Menu->Context.GetActionForCommand(FGraphEditorCommands::Get().BreakNodeLinks, Commands);
				for (const auto& Block : Box.GetBlocks())
				{
					if (const auto Info = Block->GetAction())
					{
						const auto List = Block->GetActionList();
						Items.Add(Info->GetCommandName(), List && List->CanExecuteAction(Info.ToSharedRef()));
					}
					else if (!Block->GetExtensionHook().IsNone())
						Items.Add(Block->GetExtensionHook(), Block->GetDirectActions().CanExecute());
				}
				return true;
			});
		}
	};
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
		FocusView(*View);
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

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestGraphNativeCommands, "SimpleQuest.GraphEditor.NativeEditingContract",
	QuestGraphEditingTests::Flags)
bool FQuestGraphNativeCommands::RunTest(const FString& Parameters)
{
	using namespace QuestGraphEditingTests;
	FCompileFixture Quest(*NewPackageName());
	UEdGraph* QuestGraph = Quest.Graph->QuestlineEdGraph;
	TArray<UQuestlineNode_Step*> Steps;
	QuestGraph->GetNodesOfClass(Steps);
	UEdGraphPin* QuestOutput = Steps[0]->FindPinChecked(TEXT("Any Outcome"));
	UEdGraphPin* QuestInput = Steps[1]->FindPinChecked(TEXT("Activate"));
	if (!TestTrue(TEXT("Quest edge established"), QuestGraph->GetSchema()->TryCreateConnection(QuestOutput, QuestInput))) return false;

	UPackage* Package = CreatePackage(*(TEXT("/Temp/Automation/SimpleQuest/") + FGuid::NewGuid().ToString() + TEXT("/BP_EditingFixture")));
	UBlueprint* BP = FKismetEditorUtilities::CreateBlueprint(AActor::StaticClass(), Package, TEXT("BP_EditingFixture"), BPTYPE_Normal);
	if (!BP || !TestFalse(TEXT("Real Blueprint event graph exists"), BP->UbergraphPages.IsEmpty())) return false;
	UEdGraph* K2 = BP->UbergraphPages[0];
	auto Branch = [K2]()
	{
		FGraphNodeCreator<UK2Node_IfThenElse> Creator(*K2);
		UK2Node_IfThenElse* Node = Creator.CreateNode();
		Creator.Finalize();
		return Node;
	};
	auto* BranchA = Branch();
	auto* BranchB = Branch();
	BranchB->NodePosX = 576;
	UEdGraphPin* K2Output = BranchA->GetThenPin();
	if (!TestTrue(TEXT("Blueprint edge established"), K2->GetSchema()->TryCreateConnection(K2Output, BranchB->GetExecPin()))) return false;

	UAssetEditorSubsystem* Assets = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
	ON_SCOPE_EXIT
	{
		Assets->CloseAllEditorsForAsset(BP);
		Assets->CloseAllEditorsForAsset(Quest.Graph);
		Package->SetDirtyFlag(false);
	};
	Assets->OpenEditorForAsset(BP);
	FKismetEditorUtilities::BringKismetToFocusAttentionOnObject(K2);
	auto Native = SGraphEditor::FindGraphEditorForGraph(K2);
	Assets->OpenEditorForAsset(Quest.Graph);
	auto Story = SGraphEditor::FindGraphEditorForGraph(QuestGraph);
	if (!TestTrue(TEXT("Both asset editors created their graph views"), Native && Story)) return false;

	auto Select = [](SGraphEditor& View, UEdGraphNode* A, UEdGraphNode* B)
	{
		FocusView(View);
		View.GetGraphPanel()->Update();
		View.SlatePrepass(1.f);
		View.ClearSelectionSet();
		View.SetNodeSelection(A, true);
		View.SetNodeSelection(B, true);
	};
	FMenuSnapshot Reference, Actual;
	Select(*Native, BranchA, BranchB);
	if (!TestTrue(TEXT("Visible Blueprint node menu"), Reference.Read(*Native, BranchA))) return false;
	Select(*Story, Steps[0], Steps[1]);
	if (!TestTrue(TEXT("Visible quest node menu"), Actual.Read(*Story, Steps[0]))) return false;
	const auto& Generic = FGenericCommands::Get();
	const auto& GraphCommands = FGraphEditorCommands::Get();
	const TArray<TSharedPtr<FUICommandInfo>> SharedCommands = {Generic.Delete, Generic.Cut, Generic.Copy, Generic.Duplicate,
		GraphCommands.ReconstructNodes, GraphCommands.BreakNodeLinks};
	for (const auto& Command : SharedCommands)
	{
		const FName Name = Command->GetCommandName();
		const bool* Stock = Reference.Items.Find(Name);
		const bool* Plugin = Actual.Items.Find(Name);
		TestNotNull(*FString::Printf(TEXT("Reference exposes %s"), *Name.ToString()), Stock);
		TestNotNull(*FString::Printf(TEXT("Story exposes %s"), *Name.ToString()), Plugin);
		if (Stock && Plugin) TestEqual(*Name.ToString(), *Plugin, *Stock);
	}
	for (const FName Name : {FName(TEXT("Alignment")), Generic.Rename->GetCommandName(), FName(TEXT("MultiCommentDesc"))})
	{
		TestTrue(*FString::Printf(TEXT("Stock menu includes %s"), *Name.ToString()), Reference.Items.Contains(Name));
		TestTrue(*FString::Printf(TEXT("Story menu includes %s"), *Name.ToString()), Actual.Items.Contains(Name));
	}
	if (TestTrue(TEXT("Actual menu command lists"), Reference.Commands && Actual.Commands))
	{
		const TArray<TSharedPtr<FUICommandInfo>> Layout = {GraphCommands.AlignNodesTop, GraphCommands.AlignNodesMiddle,
			GraphCommands.AlignNodesBottom, GraphCommands.AlignNodesLeft, GraphCommands.AlignNodesCenter,
			GraphCommands.AlignNodesRight, GraphCommands.DistributeNodesHorizontally, GraphCommands.DistributeNodesVertically,
			GraphCommands.StackNodesHorizontally, GraphCommands.StackNodesVertically, GraphCommands.StraightenConnections};
		for (const auto& Command : Layout)
		{
			const bool bReference = Reference.Commands->CanExecuteAction(Command.ToSharedRef());
			TestTrue(*FString::Printf(TEXT("Quest maps %s"), *Command->GetCommandName().ToString()),
				Actual.Commands->GetActionForCommand(Command) != nullptr);
			TestEqual(*Command->GetCommandName().ToString(), Actual.Commands->CanExecuteAction(Command.ToSharedRef()), bReference);
		}
		Steps[0]->NodePosY = 64;
		Steps[1]->NodePosY = 384;
		if (Actual.Commands->TryExecuteAction(GraphCommands.AlignNodesTop.ToSharedRef()))
		{
			TestEqual(TEXT("Native layout moves the actual story nodes"), Steps[0]->NodePosY, Steps[1]->NodePosY);
			TestTrue(TEXT("Alignment is undoable"), GEditor->UndoTransaction());
			TestEqual(TEXT("Undo restores original Y"), Steps[1]->NodePosY, 384);
			TestTrue(TEXT("Alignment can be redone"), GEditor->RedoTransaction());
		}
		else AddError(TEXT("Story cannot execute native alignment"));
	}
	FMenuSnapshot StockPin, StoryPin;
	FocusView(*Native);
	const bool bStockPin = TestTrue(TEXT("Blueprint pin menu"), StockPin.Read(*Native, BranchA, K2Output));
	FocusView(*Story);
	if (TestTrue(TEXT("Story pin menu"), StoryPin.Read(*Story, Steps[0], QuestOutput)) && bStockPin)
	{
		for (const FName Name : {GraphCommands.BreakThisLink->GetCommandName(), GraphCommands.SelectAllOutputNodes->GetCommandName()})
		{
			TestTrue(*FString::Printf(TEXT("Stock pin includes %s"), *Name.ToString()), StockPin.Items.Contains(Name));
			TestTrue(*FString::Printf(TEXT("Story pin includes %s"), *Name.ToString()), StoryPin.Items.Contains(Name));
		}
	}
	FocusView(*Native);
	TestTrue(TEXT("Ctrl+A selects all in stock graph"), Press(*Native, EKeys::A, true));
	TestEqual(TEXT("Native selection count"), Native->GetSelectedNodes().Num(), K2->Nodes.Num());
	FocusView(*Story);
	TestTrue(TEXT("Ctrl+A selects all in story graph"), Press(*Story, EKeys::A, true));
	TestEqual(TEXT("Story selection count"), Story->GetSelectedNodes().Num(), QuestGraph->Nodes.Num());
	auto CheckSurface = [this](SGraphEditor& View, UEdGraphPin* Output, UEdGraphPin* Input)
	{
		FocusView(View);
		SGraphPanel* Panel = View.GetGraphPanel();
		UEdGraph* Graph = View.GetCurrentGraph();
		const FVector2f Where(144, 96);
		const auto Search = Panel->SummonContextMenu(Panel->GetCachedGeometry().LocalToAbsolute(Where), Where, nullptr, nullptr, {});
		TestTrue(TEXT("Background opens searchable node palette"), Search.IsValid() && Search->SupportsKeyboardFocus());
		Panel->DismissContextMenu();
		Panel->Update();
		const auto Node = Panel->GetNodeWidgetFromGuid(Output->GetOwningNode()->NodeGuid);
		const auto Pin = Node ? Node->FindWidgetForPin(Output) : nullptr;
		if (!TestTrue(TEXT("Live output pin widget"), Pin.IsValid())) return;
		const FPointerEvent AltClick(0, Where, Where, {EKeys::LeftMouseButton}, EKeys::LeftMouseButton, 0.f,
			FModifierKeysState(false, false, false, false, true, false, false, false, false));
		Pin->OnPinMouseDown(Pin->GetCachedGeometry(), AltClick);
		TestFalse(TEXT("Alt+click disconnects real edge"), Output->LinkedTo.Contains(Input));
		TestTrue(TEXT("Undo disconnect restores edge"), GEditor->UndoTransaction() && Output->LinkedTo.Contains(Input));
		const int32 Before = Graph->Nodes.Num();
		Graph->GetSchema()->OnPinConnectionDoubleCicked(Output, Input, Where);
		TestEqual(TEXT("Double-click wire inserts one reroute"), Graph->Nodes.Num(), Before + 1);
		TestFalse(TEXT("Original edge now passes through the reroute"), Output->LinkedTo.Contains(Input));
		TestTrue(TEXT("Undo rerouting restores the original edge"), GEditor->UndoTransaction() && Output->LinkedTo.Contains(Input));
	};
	CheckSurface(*Native, K2Output, BranchB->GetExecPin());
	CheckSurface(*Story, QuestOutput, QuestInput);

	FString PreviousClipboard;
	FPlatformApplicationMisc::ClipboardPaste(PreviousClipboard);
	ON_SCOPE_EXIT { FPlatformApplicationMisc::ClipboardCopy(*PreviousClipboard); };
	auto CheckClipboard = [this, &Select, &Generic](SGraphEditor& View, UEdGraphNode* A, UEdGraphNode* B)
	{
		UEdGraph* Graph = View.GetCurrentGraph();
		Select(View, A, B);
		const int32 Before = Graph->Nodes.Num();
		FMenuSnapshot Menu;
		if (!TestTrue(TEXT("Clipboard commands use the open menu"), Menu.Read(View, A) && Menu.Commands)) return;
		if (!TestTrue(TEXT("Menu targets both selected source nodes"),
			View.GetSelectedNodes().Contains(A) && View.GetSelectedNodes().Contains(B) && View.GetSelectedNodes().Num() == 2)) return;
		if (!TestTrue(TEXT("Copy selected nodes"), Menu.Commands->TryExecuteAction(Generic.Copy.ToSharedRef()))) return;
		Press(View, EKeys::V, true);
		TestEqual(TEXT("Paste adds two nodes"), Graph->Nodes.Num(), Before + 2);
		const auto Copies = View.GetSelectedNodes();
		TestEqual(TEXT("Paste selects only new nodes"), Copies.Num(), 2);
		bool bInternalEdge = false;
		for (UObject* Object : Copies)
		{
			auto* Copy = CastChecked<UEdGraphNode>(Object);
			TestTrue(TEXT("Pasted nodes have fresh ids"), Copy->NodeGuid != A->NodeGuid && Copy->NodeGuid != B->NodeGuid);
			for (const auto* Pin : Copy->Pins)
				for (const auto* Peer : Pin->LinkedTo) bInternalEdge |= Copies.Contains(Peer->GetOwningNode());
		}
		TestTrue(TEXT("Internal link survives clipboard round trip"), bInternalEdge);
		Press(View, EKeys::Delete);
		TestEqual(TEXT("Delete affects the pasted pair only"), Graph->Nodes.Num(), Before);
		Select(View, A, B);
		Press(View, EKeys::D, true);
		TestEqual(TEXT("Duplicate creates a pair"), Graph->Nodes.Num(), Before + 2);
		TestTrue(TEXT("Undo duplicate"), GEditor->UndoTransaction());
		TestEqual(TEXT("Undo recovers the original graph"), Graph->Nodes.Num(), Before);
	};
	CheckClipboard(*Native, BranchA, BranchB);
	CheckClipboard(*Story, Steps[0], Steps[1]);

	// A held creation shortcut is handled by the focused panel only while its own preview is live.
	const int32 StockCount = K2->Nodes.Num(), StoryCount = QuestGraph->Nodes.Num();
	FocusView(*Story);
	QuestOutput = Steps[0]->FindPinChecked(TEXT("Any Outcome"));
	Story->GetGraphPanel()->Update();
	const FKeyEvent SpawnKey(EKeys::W, FModifierKeysState(), 0, false, 0, 0);
	auto SendWireShortcut = [&] { Story->GetGraphPanel()->OnKeyDown(Story->GetGraphPanel()->GetCachedGeometry(), SpawnKey); };
	Story->GetGraphPanel()->OnBeginMakingConnection(QuestOutput);
	Story->GetGraphPanel()->OnStopMakingConnection(true);
	SendWireShortcut();
	TestEqual(TEXT("Cancelled wire shortcut creates nothing"), QuestGraph->Nodes.Num(), StoryCount);
	Story->GetGraphPanel()->OnBeginMakingConnection(QuestOutput);
	SendWireShortcut();
	Story->GetGraphPanel()->OnStopMakingConnection(true);
	TestEqual(TEXT("Live wire shortcut spawns one quest step"), QuestGraph->Nodes.Num(), StoryCount + 1);
	if (QuestGraph->Nodes.Num() == StoryCount + 1)
	{
		UEdGraphNode* Added = QuestGraph->Nodes.Last();
		TestTrue(TEXT("New step wired to the initiating pin"), QuestOutput->LinkedTo.ContainsByPredicate(
			[Added](const UEdGraphPin* Pin) { return Pin && Pin->GetOwningNode() == Added; }));
	}
	TestEqual(TEXT("Other open graph had no spawn"), K2->Nodes.Num(), StockCount);
	FocusView(*Story);
	Story->ClearSelectionSet();
	Story->SetNodeSelection(Steps[0], true);
	Press(*Story, EKeys::C, true);
	if (Reference.Commands)
		TestFalse(TEXT("A quest step cannot be pasted into a Blueprint"), Reference.Commands->CanExecuteAction(Generic.Paste.ToSharedRef()));
	// Simulate a changed node definition. Refresh must call the node lifecycle and preserve existing authoring.
	Steps[0]->bShowDeactivationPins = true;
	if (auto* Old = Steps[0]->FindPin(TEXT("Deactivate"))) Steps[0]->RemovePin(Old);
	const FGuid PinId = Steps[0]->FindPinChecked(TEXT("Any Outcome"))->PinId;
	FMenuSnapshot Single;
	if (!TestTrue(TEXT("Refresh menu targets the original step"), Single.Read(*Story, Steps[0]) && Single.Commands
		&& Story->GetSelectedNodes().Num() == 1 && Story->GetSelectedNodes().Contains(Steps[0]))) return false;
	if (TestTrue(TEXT("Refresh from the real graph menu"), Single.Commands->TryExecuteAction(GraphCommands.ReconstructNodes.ToSharedRef())))
	{
		TestNotNull(TEXT("Refresh reconciles the pin layout"), Steps[0]->FindPin(TEXT("Deactivate")));
		const auto* Updated = Steps[0]->FindPinChecked(TEXT("Any Outcome"));
		TestEqual(TEXT("Refresh preserves stable pin id"), Updated->PinId, PinId);
		TestFalse(TEXT("Refresh preserves a live connection"), Updated->LinkedTo.IsEmpty());
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestGraphMixedEditing, "SimpleQuest.GraphEditor.ExtensionSelectionAndReadOnly",
	QuestGraphEditingTests::Flags)
bool FQuestGraphMixedEditing::RunTest(const FString& Parameters)
{
	using namespace QuestGraphEditingTests;
	FCompileFixture First(*NewPackageName()), Second(*NewPackageName());
	UEdGraph* Graph = First.Graph->QuestlineEdGraph;
	UEdGraph* GraphB = Second.Graph->QuestlineEdGraph;
	TArray<UQuestlineNode_Step*> Steps;
	Graph->GetNodesOfClass(Steps);
	FGraphNodeCreator<UQuestEditingTestNode> Creator(*Graph);
	auto* Unique = Creator.CreateNode();
	Creator.Finalize();
	const auto Id = Unique->NodeGuid;
	auto* Source = Steps[0]->FindPinChecked(TEXT("Any Outcome"));
	auto* Dest = Unique->FindPinChecked(TEXT("Activate"));
	if (!TestTrue(TEXT("Mixed selection has edge"), Graph->GetSchema()->TryCreateConnection(Source, Dest))) return false;
	UAssetEditorSubsystem* Assets = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
	Assets->OpenEditorForAsset(Second.Graph);
	Assets->OpenEditorForAsset(First.Graph);
	ON_SCOPE_EXIT { Assets->CloseAllEditorsForAsset(First.Graph); Assets->CloseAllEditorsForAsset(Second.Graph); };
	auto View = SGraphEditor::FindGraphEditorForGraph(Graph);
	auto Other = SGraphEditor::FindGraphEditorForGraph(GraphB);
	if (!TestTrue(TEXT("Two separate real views"), View && Other)) return false;
	Other->SetNodeSelection(GraphB->Nodes[0], true);
	const int32 OtherCount = GraphB->Nodes.Num();
	FocusView(*View);
	View->GetGraphPanel()->Update();
	View->SetNodeSelection(Steps[0], true);
	View->SetNodeSelection(Unique, true);
	FMenuSnapshot Menu;
	if (!TestTrue(TEXT("Menu on unregistered extension node"), Menu.Read(*View, Unique))) return false;
	TestTrue(TEXT("Extension inherits Copy"), Menu.Items.Contains(FGenericCommands::Get().Copy->GetCommandName()));
	FString Clipboard;
	FPlatformApplicationMisc::ClipboardPaste(Clipboard);
	ON_SCOPE_EXIT { FPlatformApplicationMisc::ClipboardCopy(*Clipboard); };
	Press(*View, EKeys::X, true);
	TestTrue(TEXT("Cut keeps non-duplicatable node"), Graph->Nodes.Contains(Unique));
	TestFalse(TEXT("Cut removes the transferable node"), Graph->Nodes.Contains(Steps[0]));
	FString Copied;
	FPlatformApplicationMisc::ClipboardPaste(Copied);
	TestFalse(TEXT("Clipboard has no non-transferable node"), Copied.Contains(Unique->GetClass()->GetPathName()));
	TestTrue(TEXT("Cut is undoable"), GEditor->UndoTransaction());
	TestTrue(TEXT("Undo restores the original edge"), Source->LinkedTo.Contains(Dest));
	TestEqual(TEXT("Identity preserved"), Unique->NodeGuid, Id);
	TestTrue(TEXT("Redo cut"), GEditor->RedoTransaction());
	TestTrue(TEXT("Protected identity also survives redo"), Graph->Nodes.Contains(Unique));
	Graph->bEditable = false;
#if !UE_VERSION_OLDER_THAN(5, 8, 0)
	View->GetGraphPanel()->UpdateAllAttributes();
#endif
	const int32 Before = Graph->Nodes.Num();
	View->ClearSelectionSet();
	View->SetNodeSelection(Steps[1], true);
	TestFalse(TEXT("Graph respects asset edit permission"), View->GetGraphPanel()->IsGraphEditable());
	Press(*View, EKeys::Delete);
	TestEqual(TEXT("Read-only Delete leaves nodes intact"), Graph->Nodes.Num(), Before);
	auto* ReadOnlyLink = Steps[1]->FindPinChecked(TEXT("Any Outcome"));
	Steps[1]->NodePosX = 0;
	Steps[1]->NodePosY = 32;
	Unique->NodePosX = 500;
	Unique->NodePosY = 384;
	Graph->bEditable = true;
	const bool bWired = Graph->GetSchema()->TryCreateConnection(ReadOnlyLink, Unique->FindPinChecked(TEXT("Activate")));
	Graph->bEditable = false;
#if !UE_VERSION_OLDER_THAN(5, 8, 0)
	View->GetGraphPanel()->UpdateAllAttributes();
#endif
	if (TestTrue(TEXT("Read-only alignment fixture has a wire"), bWired))
	{
		View->SetNodeSelection(Unique, true);
		Press(*View, EKeys::Q);
		TestEqual(TEXT("Q keeps source position in read-only mode"), Steps[1]->NodePosY, 32);
		TestEqual(TEXT("Q keeps destination position in read-only mode"), Unique->NodePosY, 384);
	}
	TestEqual(TEXT("Other graph selection unchanged"), Other->GetSelectedNodes().Num(), 1);
	TestEqual(TEXT("Other graph contents unchanged"), GraphB->Nodes.Num(), OtherCount);
	Graph->bEditable = true;
	TArray<UQuestlineNode_Step*> OtherSteps;
	GraphB->GetNodesOfClass(OtherSteps);
	auto* Here = Steps[1]->FindPinChecked(TEXT("Any Outcome"));
	auto* There = OtherSteps[0]->FindPinChecked(TEXT("Activate"));
	const auto* Schema = Graph->GetSchema();
	TestEqual(TEXT("Cannot offer a wire across different assets"), Schema->CanCreateConnection(Here, There).Response, CONNECT_RESPONSE_DISALLOW);
	TestFalse(TEXT("A dropped wire cannot change the other asset"), Schema->TryCreateConnection(Here, There));
	TestFalse(TEXT("Target pin in other asset retains its state"), There->LinkedTo.Contains(Here));
	if (There->LinkedTo.Contains(Here)) Here->BreakLinkTo(There);
	// The same target already reachable by double-click must be reachable by the native navigation command.
	FGraphNodeCreator<UQuestlineNode_Quest> InnerCreator(*Graph);
	auto* Nested = InnerCreator.CreateNode();
	InnerCreator.Finalize();
	if (!TestNotNull(TEXT("Nested quest has its own graph"), Nested->GetInnerGraph())) return false;
	FocusView(*View);
	View->GetGraphPanel()->Update();
	View->ClearSelectionSet();
	View->SetNodeSelection(Nested, true);
	FMenuSnapshot Navigation;
	if (!TestTrue(TEXT("Nested quest navigation menu"), Navigation.Read(*View, Nested))) return false;
	const auto Go = FGraphEditorCommands::Get().GoToDefinition.ToSharedRef();
	TestTrue(TEXT("Nested graph advertises Go To Definition"), Navigation.Items.Contains(Go->GetCommandName()));
	if (Navigation.Commands && Navigation.Commands->CanExecuteAction(Go))
	{
		Navigation.Commands->TryExecuteAction(Go);
		View.Reset();
		auto Inside = SGraphEditor::FindGraphEditorForGraph(Nested->GetInnerGraph());
		if (TestTrue(TEXT("Native navigation opened the nested graph"), Inside.IsValid()))
		{
			Press(*Inside, EKeys::LeftBracket, true);
			auto Root = SGraphEditor::FindGraphEditorForGraph(Graph);
			if (!TestTrue(TEXT("Back returned to the root graph"), Root.IsValid())) return false;
			Inside.Reset();
			Graph->RemoveNode(Nested);
			FocusView(*Root);
			Press(*Root, EKeys::RightBracket, true);
			TestFalse(TEXT("Forward skips the removed quest"), SGraphEditor::FindGraphEditorForGraph(Nested->GetInnerGraph()).IsValid());
		}
	}
	else AddError(TEXT("Native command cannot reach the nested graph"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestPasteSignals, "SimpleQuest.GraphEditor.PasteRemapsLocalSignals", QuestGraphEditingTests::Flags)
bool FQuestPasteSignals::RunTest(const FString& Parameters)
{
	using namespace QuestGraphEditingTests;
	FCompileFixture Fixture(*NewPackageName()), Target(*NewPackageName());
	auto* Graph = Fixture.Graph->QuestlineEdGraph.Get();
	auto* Outer = AddNode<UQuestlineNode_Quest>(*Graph);
	auto* Source = AddNode<UQuestlineNode_Step>(*Outer->GetInnerGraph());
	auto* Inner = AddNode<UQuestlineNode_Quest>(*Outer->GetInnerGraph());
	TArray<UQuestlineNode_Entry*> Entries;
	Inner->GetInnerGraph()->GetNodesOfClass(Entries);
	if (!TestEqual(TEXT("Nested graph has one entry"), Entries.Num(), 1)) return false;
	FIncomingSignalPinSpec& Local = Entries[0]->IncomingSignals.AddDefaulted_GetRef();
	Local.SourceNodeGuid = Source->QuestGuid;
	Local.CachedSourceLabel = TEXT("Source");
	Local.bExposed = true;
	FIncomingSignalPinSpec& External = Entries[0]->IncomingSignals.AddDefaulted_GetRef();
	External.SourceNodeGuid = Source->QuestGuid;
	External.ParentAsset = FSoftObjectPath(Fixture.Graph);
	External.CachedSourceLabel = TEXT("External");
	Inner->GetInnerGraph()->GetSchema()->ReconstructNode(*Entries[0]);
	auto* Destination = AddNode<UQuestlineNode_Step>(*Inner->GetInnerGraph());
	if (!TestTrue(TEXT("Source-qualified entry leads to a destination"),
		Inner->GetInnerGraph()->GetSchema()->TryCreateConnection(Entries[0]->FindPinChecked(TEXT("Any (Source)")),
			Destination->FindPinChecked(TEXT("Activate"))))) return false;

	auto* Editors = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
	Editors->OpenEditorForAsset(Fixture.Graph);
	Editors->OpenEditorForAsset(Target.Graph);
	ON_SCOPE_EXIT { Editors->CloseAllEditorsForAsset(Fixture.Graph); Editors->CloseAllEditorsForAsset(Target.Graph); };
	FString Clipboard;
	FPlatformApplicationMisc::ClipboardPaste(Clipboard);
	ON_SCOPE_EXIT { FPlatformApplicationMisc::ClipboardCopy(*Clipboard); };
	auto View = SGraphEditor::FindGraphEditorForGraph(Graph);
	auto TargetView = SGraphEditor::FindGraphEditorForGraph(Target.Graph->QuestlineEdGraph);
	if (!TestTrue(TEXT("Both assets open real graph views"), View && TargetView)) return false;
	FocusView(*View);
	View->SetNodeSelection(Outer, true);
	if (!TestTrue(TEXT("Duplicate command handled"), Press(*View, EKeys::D, true))) return false;

	auto CheckSelection = [&](SGraphEditor& Editor)
	{
		const auto& Selected = Editor.GetSelectedNodes();
		if (!TestEqual(TEXT("Only the copied quest is selected"), Selected.Num(), 1)) return;
		auto* Copy = Cast<UQuestlineNode_Quest>(*Selected.CreateConstIterator());
		if (!TestTrue(TEXT("Copied outer quest exists"), Copy && Copy != Outer && Copy->GetInnerGraph())) return;
		TArray<UQuestlineNode_Step*> Steps;
		TArray<UQuestlineNode_Quest*> Quests;
		Copy->GetInnerGraph()->GetNodesOfClass(Steps);
		Copy->GetInnerGraph()->GetNodesOfClass(Quests);
		if (Steps.Num() != 1 || Quests.Num() != 1) { AddError(TEXT("Nested copy is incomplete")); return; }
		TArray<UQuestlineNode_Entry*> CopiedEntries;
		Quests[0]->GetInnerGraph()->GetNodesOfClass(CopiedEntries);
		if (CopiedEntries.Num() != 1 || CopiedEntries[0]->IncomingSignals.Num() != 2)
		{ AddError(TEXT("Copied entry lost a source")); return; }
		TestNotEqual(TEXT("Copied step has its own identity"), Steps[0]->QuestGuid, Source->QuestGuid);
		TestEqual(TEXT("Copied entry listens to copied source"), CopiedEntries[0]->IncomingSignals[0].SourceNodeGuid, Steps[0]->QuestGuid);
		TestEqual(TEXT("External source keeps its original identity"), CopiedEntries[0]->IncomingSignals[1].SourceNodeGuid, Source->QuestGuid);
		const auto* Pin = CopiedEntries[0]->FindPin(TEXT("Any (Source)"));
		TestTrue(TEXT("Copied entry keeps its outgoing wire"), Pin && Pin->LinkedTo.Num() == 1);
	};
	CheckSelection(*View);
	TestTrue(TEXT("Undo duplicate"), GEditor->UndoTransaction());
	TestTrue(TEXT("Redo duplicate"), GEditor->RedoTransaction());
	FocusView(*TargetView);
	if (TestTrue(TEXT("Paste into a different asset"), Press(*TargetView, EKeys::V, true))) CheckSelection(*TargetView);
	TestEqual(TEXT("Original signal still uses original source"), Entries[0]->IncomingSignals[0].SourceNodeGuid, Source->QuestGuid);
	return true;
}

// REQ-NARRATIVE-GRAPH-EDITING. Re-importing the copied Entry must preserve its real gameplay route.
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

	TStrongObjectPtr<UGameInstance> Instance(NewObject<UGameInstance>(GEngine));
	Instance->InitializeStandalone();
	UWorld* World = Instance->GetWorld();
	if (!TestNotNull(TEXT("Runtime has a world"), World)) return false;
	ON_SCOPE_EXIT
	{
		Instance->Shutdown();
		GEngine->DestroyWorldContext(World);
		World->DestroyWorld(false);
	};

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
	UFunction* Complete = CopyObjective->FindFunction(TEXT("CompleteObjectiveWithOutcome"));
	const FStructProperty* OutcomeField = Complete ? FindFProperty<FStructProperty>(Complete, TEXT("OutcomeTag")) : nullptr;
	if (!TestTrue(TEXT("The Blueprint completion action and test outcome are available"), OutcomeField && Outcome.IsValid())) return false;
	FStructOnScope Completion(Complete);
	*OutcomeField->ContainerPtrToValuePtr<FGameplayTag>(Completion.GetStructMemory()) = Outcome;
	CopyObjective->ProcessEvent(Complete, Completion.GetStructMemory());
	TestTrue(TEXT("Completing the copied source starts only the copied destination"),
		Active(TEXT("Branch_1.Target")) && !Active(TEXT("Branch.Target")));
	OriginalObjective->ProcessEvent(Complete, Completion.GetStructMemory());
	TestTrue(TEXT("Completing the original source starts its own destination"),
		Active(TEXT("Branch.Target")) != nullptr);
	return true;
}

// REQ-NARRATIVE-GRAPH-EDITING. Giving two sources the same outcome changes the original pin's display name.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestImportKeepsExistingOutcome, "SimpleQuest.GraphEditor.ImportKeepsExistingOutcome",
	QuestGraphEditingTests::Flags)
bool FQuestImportKeepsExistingOutcome::RunTest(const FString&)
{
	using namespace QuestGraphEditingTests;
	FCompileFixture Fixture(*NewPackageName());
	auto* Root = Fixture.Graph->QuestlineEdGraph.Get();
	const FGameplayTag Outcome = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"), false);
	if (!TestTrue(TEXT("The test outcome is registered"), Outcome.IsValid())) return false;

	auto AddSource = [&](const TCHAR* Label)
	{
		auto* Source = AddNode<UQuestlineNode_Quest>(*Root);
		Source->NodeLabel = FText::FromString(Label);
		auto* Exit = AddNode<UQuestlineNode_Exit>(*Source->GetInnerGraph());
		Exit->OutcomeTag = Outcome;
		Source->RebuildOutcomePinsFromInnerGraph();
		return Source->FindPin(Outcome.GetTagName(), EGPD_Output);
	};
	auto* Left = AddSource(TEXT("FirstSource"));
	auto* Right = AddSource(TEXT("SecondSource"));
	auto* Receiver = AddNode<UQuestlineNode_Quest>(*Root);
	auto* Activate = Receiver->FindPinChecked(TEXT("Activate"));
	auto* Inner = Receiver->GetInnerGraph();
	TArray<UQuestlineNode_Entry*> Entries;
	Inner->GetNodesOfClass(Entries);
	if (!TestTrue(TEXT("First source is connected"), Left && Right && Entries.Num() == 1
		&& Root->GetSchema()->TryCreateConnection(Left, Activate))) return false;

	auto* Entry = Entries[0];
	Entry->ImportOutcomePinsFromParent();
	auto* Pin = Entry->FindPin(TEXT("Solved"), EGPD_Output);
	auto* Step = AddNode<UQuestlineNode_Step>(*Inner);
	Step->ObjectiveClass = UCountingQuestObjective::StaticClass();
	auto* Target = Step->FindPinChecked(TEXT("Activate"));
	if (!TestTrue(TEXT("The single imported outcome is wired"), Pin && Inner->GetSchema()->TryCreateConnection(Pin, Target))) return false;
	const FGuid SourcePinId = Pin->PinId;
	Pin->bOrphanedPin = true; // A legacy pin still has its undisputed, saved label and wire.

	if (!TestTrue(TEXT("Second source reaches the same quest"), Root->GetSchema()->TryCreateConnection(Right, Activate))) return false;
	Entry->ImportOutcomePinsFromParent();
	const auto* Existing = Entry->FindPin(TEXT("Solved (FirstSource)"), EGPD_Output);
	const auto* Added = Entry->FindPin(TEXT("Solved (SecondSource)"), EGPD_Output);
	TestTrue(TEXT("The known original output is recovered with its wire"), Existing && !Existing->bOrphanedPin
		&& Existing->PinId == SourcePinId && Existing->LinkedTo.Contains(Target) && Target->LinkedTo.Contains(Existing));
	TestTrue(TEXT("The other source gets its own unconnected pin"), Added && Added->LinkedTo.IsEmpty());

	auto* LegacyPin = Entry->CreatePin(EGPD_Output, TEXT("QuestOutcome"), TEXT("Solved (Unknown)"));
	auto* LegacyStep = AddNode<UQuestlineNode_Step>(*Inner);
	LegacyStep->ObjectiveClass = UCountingQuestObjective::StaticClass();
	LegacyPin->MakeLinkTo(LegacyStep->FindPinChecked(TEXT("Activate")));
	LegacyPin->bOrphanedPin = true;
	Entry->ImportOutcomePinsFromParent();
	TestTrue(TEXT("A stale wire with an unknown owner remains available to recover manually"),
		LegacyPin->bOrphanedPin && LegacyPin->LinkedTo.Num() == 1);

	FQuestlineGraphCompiler Compiler;
	TestTrue(TEXT("Compile the known routes"), Compiler.Compile(Fixture.Graph));
	TestTrue(TEXT("The diagnostic identifies the ambiguous Entry output"), Compiler.GetMessages().ContainsByPredicate(
		[](const TSharedRef<FTokenizedMessage>& Message)
		{
			const FString Text = Message->ToText().ToString();
			return Message->GetSeverity() == EMessageSeverity::Warning && Text.Contains(TEXT("Entry output"))
				&& Text.Contains(TEXT("Solved (Unknown)"));
		}));
	return true;
}

namespace QuestGraphEditingTests
{
	bool ExecuteEntryMenu(UQuestlineNode_Entry& Entry, FName Action)
	{
		auto* Menu = NewObject<UToolMenu>();
		auto* Context = NewObject<UGraphNodeContextMenuContext>(Menu);
		Context->Init(Entry.GetGraph(), &Entry, nullptr, false);
		Entry.GetNodeContextMenuActions(Menu, Context);
		const auto Widget = UToolMenus::Get()->GenerateWidget(Menu);
		if (Widget->GetType() != TEXT("SMultiBoxWidget")) return false;
		for (const auto& Block : StaticCastSharedRef<SMultiBoxWidget>(Widget)->GetMultiBox()->GetBlocks())
		{
			if (Block->GetExtensionHook() == Action) return Block->GetDirectActions().Execute();
		}
		return false;
	}

	// Drive the same nested property handle as the Entry Details panel, with its real transaction.
	class FEntryExposureHandle final : public IDetailCustomization
	{
	public:
		FEntryExposureHandle(int32 InIndex, TSharedPtr<IPropertyHandle>& InHandle) : Index(InIndex), Handle(InHandle) {}

		virtual void CustomizeDetails(IDetailLayoutBuilder& Layout) override
		{
			const auto Array = Layout.GetProperty(GET_MEMBER_NAME_CHECKED(UQuestlineNode_Entry, IncomingSignals))->AsArray();
			if (Array) Handle = Array->GetElement(Index)->GetChildHandle(GET_MEMBER_NAME_CHECKED(FIncomingSignalPinSpec, bExposed));
		}

	private:
		int32 Index;
		TSharedPtr<IPropertyHandle>& Handle;
	};

	bool SetEntryExposure(UQuestlineNode_Entry& Entry, const FGuid& Source, bool bExposed)
	{
		const int32 Index = Entry.IncomingSignals.IndexOfByPredicate([&Source](const FIncomingSignalPinSpec& Spec)
		{
			return Spec.SourceNodeGuid == Source;
		});
		if (Index == INDEX_NONE) return false;
		TSharedPtr<IPropertyHandle> Handle;
		FDetailsViewArgs Args;
		Args.bUpdatesFromSelection = false;
		auto& Properties = FModuleManager::LoadModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor"));
		const auto View = Properties.CreateDetailView(Args);
		View->RegisterInstancedCustomPropertyLayout(Entry.GetClass(), FOnGetDetailCustomizationInstance::CreateLambda([Index, &Handle]
		{
			return MakeShared<FEntryExposureHandle>(Index, Handle);
		}));
		View->SetObject(&Entry);
		return Handle && Handle->SetValue(bExposed) == FPropertyAccess::Success && Entry.IncomingSignals[Index].bExposed == bExposed;
	}

	bool PlaysEntryRoute(FAutomationTestBase& Test, UQuestlineGraph& Graph, FGameplayTag Outcome, bool bFirstSource, bool bExpectTarget,
		const FString& Placement = FString(), const TCHAR* OtherPlacement = nullptr,
		bool bExpectOrdinaryEntry = false, const TCHAR* TargetPath = TEXT("Receiver.Target"))
	{
		TStrongObjectPtr<UGameInstance> Instance(NewObject<UGameInstance>(GEngine));
		Instance->InitializeStandalone();
		UWorld* World = Instance->GetWorld();
		if (!Test.TestNotNull(TEXT("A standalone game world is available"), World)) return false;
		ON_SCOPE_EXIT
		{
			Instance->Shutdown();
			GEngine->DestroyWorldContext(World);
			World->DestroyWorld(false);
		};

		auto Active = [&](const TCHAR* Leaf)
		{
			const FName Name(Graph.GetCompiledIdentityTag().ToString() + TEXT(".") + Placement + Leaf);
			return USimpleQuestBlueprintLibrary::GetActiveObjectiveForTag(World, FGameplayTag::RequestGameplayTag(Name, false));
		};
		USimpleQuestBlueprintLibrary::StartQuestline(World, &Graph);
		auto* Objective = Active(bFirstSource ? TEXT("FirstSource.Work") : TEXT("SecondSource.Work"));
		auto* Complete = Objective ? Objective->FindFunction(TEXT("CompleteObjectiveWithOutcome")) : nullptr;
		const auto* Field = Complete ? FindFProperty<FStructProperty>(Complete, TEXT("OutcomeTag")) : nullptr;
		if (!Test.TestTrue(TEXT("The selected source is active, and Target is waiting"), Field && !Active(TargetPath)))
		{
			return false;
		}
		FStructOnScope Parameters(Complete);
		*Field->ContainerPtrToValuePtr<FGameplayTag>(Parameters.GetStructMemory()) = Outcome;
		Objective->ProcessEvent(Complete, Parameters.GetStructMemory());
		if (bExpectOrdinaryEntry)
		{
			Test.TestNotNull(TEXT("The ordinary Entered route starts independently of the named outcome"),
				Active(TEXT("Receiver.Ordinary")));
		}
		if (OtherPlacement)
		{
			const FName Other(Graph.GetCompiledIdentityTag().ToString() + TEXT(".") + OtherPlacement + TEXT(".") + TargetPath);
			const auto* State = Instance->GetSubsystem<UQuestStateSubsystem>();
			const auto OtherTag = FGameplayTag::RequestGameplayTag(Other, false);
			Test.TestTrue(TEXT("There is no entry for the other contextual target"),
				OtherTag.IsValid() && State && !State->GetAllEntries().Contains(OtherTag));
		}
		return Test.TestEqual(bFirstSource ? TEXT("First source owns the wire when exposed") : TEXT("Second source never uses the first source's wire"),
			Active(TargetPath) != nullptr, bExpectTarget);
	}
}

// REQ-NARRATIVE-GRAPH-EDITING. Visibility changes must preserve ownership and gameplay routing of Entry wires.
IMPLEMENT_COMPLEX_AUTOMATION_TEST(FQuestEntryKeepsSourceWire, "SimpleQuest.GraphEditor.EntryKeepsSourceWire",
	QuestGraphEditingTests::Flags)
void FQuestEntryKeepsSourceWire::GetTests(TArray<FString>& Names, TArray<FString>& Commands) const
{
	Names = Commands = { TEXT("ImportReturnedSources"), TEXT("ClearUnused"), TEXT("DetailsExposure"),
		TEXT("ApplyJsonFree"), TEXT("ApplyJsonWired"), TEXT("ApplyTsvFree"), TEXT("ApplyTsvWired"),
		TEXT("ApplyJsonAmbiguousCreate"), TEXT("ApplyTsvAmbiguousCreate"),
		TEXT("EnteredRoundTrip"), TEXT("LinkedPlacements"), TEXT("LinkedPlacementsThroughForward"),
		TEXT("DeactivatedOutput"), TEXT("DeactivatedLegacyJson"), TEXT("DeactivatedLegacyTsv"), TEXT("ExternalSourceMoved") };
}

bool FQuestEntryKeepsSourceWire::RunTest(const FString& Scenario)
{
	using namespace QuestGraphEditingTests;
	const FString UniqueID = TEXT("EntryRouting_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const FString PackageName = TEXT("/Game/SimpleQuestAutomation/") + UniqueID + TEXT("/QL_EntryRouting");
	FCompileFixture Fixture(*PackageName);
	Fixture.Graph->SetQuestlineID(UniqueID);
	const bool bApply = Scenario.StartsWith(TEXT("Apply"));
	const bool bAmbiguousCreate = Scenario.EndsWith(TEXT("AmbiguousCreate"));
	const bool bEntered = Scenario == TEXT("EnteredRoundTrip");
	const bool bThroughForward = Scenario == TEXT("LinkedPlacementsThroughForward");
	const bool bLegacyDeactivation = Scenario.StartsWith(TEXT("DeactivatedLegacy"));
	const bool bDeactivated = Scenario == TEXT("DeactivatedOutput") || bLegacyDeactivation;
	const FGameplayTag Solved = bEntered ? TAG_TestEntryOutcome.GetTag() : bDeactivated ? TAG_TestDeactivatedOutcome.GetTag()
		: FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	auto* Root = Fixture.Graph->QuestlineEdGraph.Get();
	auto* Receiver = AddNode<UQuestlineNode_Quest>(*Root);
	Receiver->NodeLabel = FText::FromString(TEXT("Receiver"));
	auto EntryOf = [](UEdGraph* Graph)
	{
		TArray<UQuestlineNode_Entry*> Entries;
		Graph->GetNodesOfClass(Entries);
		return Entries.Num() == 1 ? Entries[0] : nullptr;
	};
	auto Wire = [](UEdGraphNode* From, FName Output, UEdGraphNode* To, FName Input = TEXT("Activate"))
	{
		return From && To && From->GetSchema()->TryCreateConnection(From->FindPin(Output, EGPD_Output), To->FindPin(Input, EGPD_Input));
	};
	auto AddSource = [&](const TCHAR* Label)
	{
		auto* Source = AddNode<UQuestlineNode_Quest>(*Root);
		Source->NodeLabel = FText::FromString(Label);
		auto* Inner = Source->GetInnerGraph();
		auto* Work = AddNode<UQuestlineNode_Step>(*Inner);
		Work->NodeLabel = FText::FromString(TEXT("Work"));
		Work->ObjectiveClass = UCountingQuestObjective::StaticClass();
		auto* Exit = AddNode<UQuestlineNode_Exit>(*Inner);
		Exit->OutcomeTag = Solved;
		Source->RebuildOutcomePinsFromInnerGraph();
		if (!Wire(EntryOf(Root), TEXT("Entered"), Source) || !Wire(EntryOf(Inner), TEXT("Entered"), Work)
			|| !Wire(Work, TEXT("Any Outcome"), Exit, TEXT("Outcome"))) return static_cast<UQuestlineNode_Quest*>(nullptr);
		if (!bThroughForward) return Wire(Source, Solved.GetTagName(), Receiver) ? Source : nullptr;

		auto* Relay = AddNode<UQuestlineNode_AddFact>(*Root);
		return Wire(Source, Solved.GetTagName(), Relay, TEXT("Enter")) && Wire(Relay, TEXT("Forward"), Receiver) ? Source : nullptr;
	};
	auto* First = AddSource(TEXT("FirstSource"));
	auto* Second = AddSource(TEXT("SecondSource"));
	auto* Inner = Receiver->GetInnerGraph();
	auto* Entry = EntryOf(Inner);
	auto* Target = AddNode<UQuestlineNode_Step>(*Inner);
	Target->NodeLabel = FText::FromString(TEXT("Target"));
	Target->ObjectiveClass = UCountingQuestObjective::StaticClass();
	const auto Import = [&] { return ExecuteEntryMenu(*Entry, TEXT("ImportOutcomePins")); };
	if (!TestTrue(TEXT("Import two sources with the same outcome"), First && Second && Entry && Import())) return false;

	if (bEntered)
	{
		auto* Ordinary = AddNode<UQuestlineNode_Step>(*Inner);
		Ordinary->NodeLabel = FText::FromString(TEXT("Ordinary"));
		Ordinary->ObjectiveClass = UCountingQuestObjective::StaticClass();
		auto** Entered = Entry->Pins.FindByPredicate([](const UEdGraphPin* Pin)
		{
			return Pin && Pin->Direction == EGPD_Output && Pin->PinType.PinCategory == TEXT("QuestActivation")
				&& Pin->PinName == TEXT("Entered");
		});
		if (!TestTrue(TEXT("Author a separate ordinary Entered route"),
			Entered && Inner->GetSchema()->TryCreateConnection(*Entered, Ordinary->FindPinChecked(TEXT("Activate"))))) return false;
	}

	const bool bDetails = Scenario == TEXT("DetailsExposure");
	if ((bDetails || bApply || bEntered || bDeactivated) && !TestTrue(TEXT("Hide the second signal before wiring the single visible pin"),
		SetEntryExposure(*Entry, Second->QuestGuid, false))) return false;
	const bool bMove = Scenario == TEXT("ExternalSourceMoved");
	const FString ExternalFolder = FPackageName::GetLongPackagePath(PackageName);
	const FSoftObjectPath OriginalSource(ExternalFolder + TEXT("/External.External"));
	const FSoftObjectPath MovedSource(ExternalFolder + TEXT("/Moved.Moved"));
	if (bMove)
	{
		auto* Signal = Entry->IncomingSignals.FindByPredicate([&](const FIncomingSignalPinSpec& Spec)
		{
			return Spec.SourceNodeGuid == First->QuestGuid;
		});
		if (!TestNotNull(TEXT("The linked reference can be represented as a soft path"), Signal)) return false;
		Signal->ParentAsset = OriginalSource;
		Entry->RefreshOutcomePins();
	}
	auto PinFor = [&](const UQuestlineNode_Quest& Source) -> UEdGraphPin*
	{
		const auto* Signal = Entry->IncomingSignals.FindByPredicate([&](const FIncomingSignalPinSpec& Spec)
		{
			return Spec.SourceNodeGuid == Source.QuestGuid;
		});
		return Signal ? Entry->FindActiveOutcomePin(*Signal) : nullptr;
	};
	auto* TargetInput = Target->FindPinChecked(TEXT("Activate"));
	auto* OriginalPin = PinFor(*First);
	if (!TestTrue(TEXT("Wire only the first source's outcome to Target"), OriginalPin &&
		Inner->GetSchema()->TryCreateConnection(OriginalPin, TargetInput))) return false;
	const FGuid Original = OriginalPin->PinId;
	const auto CheckWire = [&, this](bool bLive)
	{
		const auto* Input = Target->FindPinChecked(TEXT("Activate"));
		const auto* Output = Input->LinkedTo.Num() == 1 ? Input->LinkedTo[0] : nullptr;
		return TestTrue(TEXT("The same pin keeps both ends of the original wire and the expected active state"),
			Output && Output->PinId == Original && Output->bOrphanedPin == !bLive && Output->LinkedTo.Contains(Input));
	};

	if (bMove)
	{
		FAssetToolsModule::GetModule().Get().RenameReferencingSoftObjectPaths({Fixture.Package}, {{OriginalSource, MovedSource}});
		TestTrue(TEXT("Unreal updated the soft reference in the signal"), Entry->IncomingSignals.ContainsByPredicate([&](const auto& Spec)
		{
			return Spec.ParentAsset == MovedSource && Spec.SourceNodeGuid == First->QuestGuid;
		}));
		Entry->RefreshOutcomePins();
		CheckWire(true);
		if (!TestTrue(TEXT("The updated source still owns the original route"), PinFor(*First)
			&& PinFor(*First)->LinkedTo.Contains(TargetInput))) return false;

		const auto* MovedSignal = Entry->IncomingSignals.FindByPredicate([&](const auto& Spec)
		{
			return Spec.ParentAsset == MovedSource && Spec.SourceNodeGuid == First->QuestGuid;
		});
		if (!TestNotNull(TEXT("Find the moved signal"), MovedSignal)) return false;
		FIncomingSignalPinSpec ReusedSignal = *MovedSignal;
		ReusedSignal.ParentAsset = OriginalSource;
		ReusedSignal.PersistentPinGuid.Invalidate();
		ReusedSignal.CachedSourceLabel = TEXT("ReimportedSource");
		Entry->IncomingSignals.Add(MoveTemp(ReusedSignal));
		Entry->RefreshOutcomePins();
		const auto* ReusedPin = Entry->FindActiveOutcomePin(Entry->IncomingSignals.Last());
		TestTrue(TEXT("Reusing the old asset path creates a separate unwired pin"),
			ReusedPin && ReusedPin->PinId != Original && ReusedPin->LinkedTo.IsEmpty());
		return CheckWire(true);
	}

	auto* Editors = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
	const FString Filename = FPackageName::LongPackageNameToFilename(PackageName, FPackageName::GetAssetPackageExtension());
	IFileManager::Get().MakeDirectory(*FPaths::GetPath(Filename), true);
	FAssetRegistryModule::AssetCreated(Fixture.Graph);
	ON_SCOPE_EXIT
	{
		Editors->CloseAllEditorsForAsset(Fixture.Graph);
		ResetLoaders(Fixture.Package);
		FAssetRegistryModule::PackageDeleted(Fixture.Package);
		IFileManager::Get().Delete(*Filename);
		IFileManager::Get().DeleteDirectory(*FPaths::GetPath(Filename));
	};
	auto SaveAndPlay = [&, this](bool bFirstCanReachTarget)
	{
		if (!Editors->OpenEditorForAsset(Fixture.Graph)) return false;
		auto* Toolkit = Editors->FindEditorForAsset(Fixture.Graph, false);
		const auto Save = FInputBindingManager::Get().FindCommandInContext(TEXT("AssetEditor"), TEXT("SaveAsset"));
		const TGuardValue<bool> Unattended(GIsRunningUnattendedScript, true);
		if (!TestTrue(TEXT("Save from the quest editor"), Toolkit && Save
			&& static_cast<FQuestlineGraphEditor*>(Toolkit)->GetToolkitCommands()->TryExecuteAction(Save.ToSharedRef()))) return false;
		Editors->CloseAllEditorsForAsset(Fixture.Graph);

		UPackage* ReadPackage = CreatePackage(*NewPackageName());
		FLinkerInstancingContext Instancing;
		Instancing.AddPackageMapping(Fixture.Package->GetFName(), ReadPackage->GetFName());
		UPackage* Loaded = LoadPackage(ReadPackage, *PackageName, LOAD_None, nullptr, &Instancing);
		auto* Reopened = Loaded ? FindObjectFast<UQuestlineGraph>(Loaded, Fixture.Graph->GetFName()) : nullptr;
		if (!TestTrue(TEXT("Read an independent copy from disk"), Reopened && Reopened != Fixture.Graph)) return false;
		ON_SCOPE_EXIT
		{
			ResetLoaders(ReadPackage);
			FAssetRegistryModule::PackageDeleted(ReadPackage);
			Reopened->Rename(nullptr, GetTransientPackage(), REN_DontCreateRedirectors | REN_DoNotDirty | REN_NonTransactional);
		};
		if (bApply)
		{
			TArray<UQuestlineNode_Quest*> Quests;
			Reopened->QuestlineEdGraph->GetNodesOfClass(Quests);
			auto** ImportedReceiver = Quests.FindByPredicate([Receiver](const UQuestlineNode_Quest* Quest)
			{
				return Quest->QuestGuid == Receiver->QuestGuid;
			});
			auto* ImportedEntry = ImportedReceiver ? EntryOf((*ImportedReceiver)->GetInnerGraph()) : nullptr;
			if (!TestTrue(TEXT("Run Import Outcome Pins after opening the saved graph"),
				ImportedEntry && ExecuteEntryMenu(*ImportedEntry, TEXT("ImportOutcomePins")))) return false;
			// The independent disk copy runs beside the original registered asset.
			Reopened->SetQuestlineID(UniqueID + TEXT("_Readback"));
			FQuestlineGraphCompiler Compiler;
			if (!TestTrue(TEXT("The reopened graph still compiles after refreshing Entry pins"), Compiler.Compile(Reopened))) return false;
		}

		const bool bFirst = PlaysEntryRoute(*this, *Reopened, Solved, true, bFirstCanReachTarget);
		const bool bSecond = PlaysEntryRoute(*this, *Reopened, Solved, false, false);
		return bFirst && bSecond;
	};

	if (Scenario == TEXT("LinkedPlacements") || bThroughForward)
	{
		FCompileFixture Parent(*(PackageName + TEXT("_Parent")));
		Parent.Graph->SetQuestlineID(UniqueID + TEXT("_Parent"));
		auto* Outer = Parent.Graph->QuestlineEdGraph.Get();
		for (const TCHAR* Label : {TEXT("Left"), TEXT("Right")})
		{
			auto* Linked = AddNode<UQuestlineNode_LinkedQuestline>(*Outer);
			Linked->NodeLabel = FText::FromString(Label);
			Linked->LinkedGraph = Fixture.Graph;
			Linked->RebuildOutcomePinsFromLinkedGraph();
			if (!Wire(EntryOf(Outer), TEXT("Entered"), Linked)) return false;
		}
		FQuestlineGraphCompiler Compiler;
		if (!TestTrue(TEXT("Compile the two placements and standalone asset"),
			Compiler.Compile(Parent.Graph) && Compiler.Compile(Fixture.Graph))) return false;
		const bool bLeft = PlaysEntryRoute(*this, *Parent.Graph, Solved, true, true, TEXT("Left."), TEXT("Right"));
		const bool bRight = PlaysEntryRoute(*this, *Parent.Graph, Solved, true, true, TEXT("Right."), TEXT("Left"));
		return SaveAndPlay(true) && bLeft && bRight;
	}

	UQuestlineNode_Step* ActivateOnDeactivation = nullptr;
	if (bDeactivated)
	{
		auto* Property = FindFProperty<FBoolProperty>(UQuestlineNode_Entry::StaticClass(), TEXT("bShowDeactivationPins"));
		if (!Property) return false;
		for (bool bShow : {true, false, true})
		{
			Entry->PreEditChange(Property);
			Property->SetPropertyValue_InContainer(Entry, bShow);
			FPropertyChangedEvent Changed(Property);
			Entry->PostEditChangeProperty(Changed);
			CheckWire(true);
			TestEqual(TEXT("Only the deactivation exit follows its toggle"), Entry->Pins.ContainsByPredicate([](const UEdGraphPin* Pin)
			{
				return Pin && Pin->PinType.PinCategory == TEXT("QuestDeactivated") && !Pin->bOrphanedPin;
			}), bShow);
		}
		auto** Output = Entry->Pins.FindByPredicate([](const UEdGraphPin* Pin)
		{
			return Pin && Pin->Direction == EGPD_Output && Pin->PinType.PinCategory == TEXT("QuestDeactivated");
		});
		auto* Start = AddNode<UQuestlineNode_Step>(*Inner);
		ActivateOnDeactivation = Start;
		auto* Stop = AddNode<UQuestlineNode_Step>(*Inner);
		Start->NodeLabel = FText::FromString(TEXT("StartOnDeactivation"));
		Stop->NodeLabel = FText::FromString(TEXT("StopOnDeactivation"));
		for (auto* Step : { Start, Stop })
		{
			Step->ObjectiveClass = UCountingQuestObjective::StaticClass();
			Step->EnsureDeactivationPinsForAutowire();
		}
		if (!TestTrue(TEXT("Author both destinations of the deactivation output"),
			Output && Inner->GetSchema()->TryCreateConnection(*Output, Start->FindPinChecked(TEXT("Activate")))
			&& Inner->GetSchema()->TryCreateConnection(*Output, Stop->FindPinChecked(TEXT("Deactivate"))))) return false;
	}

	if (bApply || bEntered || bDeactivated)
	{
		TFunction<void(UEdGraph*)> AssignMissingGuids = [&](UEdGraph* Level)
		{
			for (UEdGraphNode* Node : Level->Nodes)
			{
				auto* QuestNode = Cast<UQuestlineNodeBase>(Node);
				if (QuestNode && !QuestNode->QuestGuid.IsValid()) QuestNode->QuestGuid = FGuid::NewGuid();
				if (auto* Content = Cast<UQuestlineNode_ContentBase>(Node))
				{
					Content->DisplayData = nullptr;
					Content->NodeLabel = FText::ChangeKey(TEXT("SimpleQuestTests"), Content->QuestGuid.ToString(), Content->NodeLabel);
				}
				if (auto* Container = Cast<UQuestlineNode_Quest>(Node)) AssignMissingGuids(Container->GetInnerGraph());
			}
		};
		AssignMissingGuids(Root);
		if (bAmbiguousCreate && !TestTrue(TEXT("Expose both owners before export"),
			SetEntryExposure(*Entry, Second->QuestGuid, true))) return false;

		auto& Module = ISimpleQuestEditorModule::Get();
		const FString Format = Scenario.StartsWith(TEXT("ApplyTsv")) || Scenario.EndsWith(TEXT("LegacyTsv"))
			? TEXT("TSV") : TEXT("JSON");
		TMap<FString, FString> Files;
		TArray<FString> Warnings;
		FString Error;
		if (!TestTrue(TEXT("Export the authored graph"), Module.ExportQuestline(Fixture.Graph, Format, nullptr, Files, Warnings, Error)))
		{
			AddError(Error);
			return false;
		}
		if (bAmbiguousCreate)
		{
			const FString PreviousKey = Entry->QuestGuid.ToString(EGuidFormats::Digits);
			const FString NewKey = FGuid::NewGuid().ToString(EGuidFormats::Digits);
			const FString QualifiedEdge = FString::Printf(TEXT("outcome(%s)"), *PinFor(*First)->PinName.ToString());
			int32 ChangedKeys = 0;
			int32 ChangedWires = 0;
			for (auto& [Name, Text] : Files)
			{
				ChangedKeys += Text.ReplaceInline(*PreviousKey, *NewKey, ESearchCase::IgnoreCase);
				ChangedWires += Text.ReplaceInline(*QualifiedEdge, TEXT("outcome(Solved)"), ESearchCase::CaseSensitive);
			}
			if (!TestTrue(TEXT("Export requests a new Entry with an ambiguous outcome"), ChangedKeys >= 2 && ChangedWires == 1))
				return false;

			FQuestInPlacePlan Plan, Applied;
			if (!TestTrue(TEXT("Read the replacement from the exported data"),
				Module.PlanInPlaceImport(Files, Format, Fixture.Graph, nullptr, false, Plan, Error))) return false;
			TestTrue(TEXT("Refuse an ambiguous pin before the replacement is applied"), !Plan.Refusals.IsEmpty());
			TestTrue(TEXT("Apply reports the refusal even with orphan deletion enabled"),
				Module.ApplyInPlaceImport(Files, Format, Fixture.Graph, nullptr, false, true, Plan, Applied, Error)
				&& !Applied.Refusals.IsEmpty());
			TestTrue(TEXT("The original Entry stays in the graph"), Inner->Nodes.Contains(Entry));
			return CheckWire(true);
		}

		if (bLegacyDeactivation)
		{
			int32 LegacyActivationCount = 0;
			for (auto& [Name, Text] : Files)
			{
				// v0.9.2 only exported the output category, regardless of the destination input.
				LegacyActivationCount += Text.ReplaceInline(TEXT("on-deactivated-activate(Deactivated)"), TEXT("deactivates(Deactivated)"));
				Text.ReplaceInline(TEXT("on-deactivated-deactivate(Deactivated)"), TEXT("deactivates(Deactivated)"));
			}
			if (!TestEqual(TEXT("Reproduce the released export of an activation wire"), LegacyActivationCount, 1)) return false;
			auto* ActivateInput = ActivateOnDeactivation->FindPinChecked(TEXT("Activate"), EGPD_Input);
			if (!TestEqual(TEXT("One live deactivation output is connected to Activate"), ActivateInput->LinkedTo.Num(), 1)) return false;
			const auto* OriginalOutput = ActivateInput->LinkedTo[0];
			FQuestInPlacePlan Plan, Applied;
			if (!TestTrue(TEXT("Read the legacy source data"),
				Module.PlanInPlaceImport(Files, Format, Fixture.Graph, nullptr, false, Plan, Error))) return false;
			TestTrue(TEXT("Apply detects the ambiguous legacy destination before editing"), !Plan.Refusals.IsEmpty());
			TestTrue(TEXT("Apply reports why the legacy wire cannot replace the live route"),
				Module.ApplyInPlaceImport(Files, Format, Fixture.Graph, nullptr, false, true, Plan, Applied, Error)
				&& !Applied.Refusals.IsEmpty());
			return TestTrue(TEXT("The old file leaves the live Activate wire in place"),
				ActivateInput->LinkedTo.Num() == 1 && ActivateInput->LinkedTo[0] == OriginalOutput);
		}

		if (bEntered || bDeactivated)
		{
			if (bDeactivated)
			{
				FQuestInPlacePlan Unchanged;
				TestTrue(TEXT("Both explicit destinations compare unchanged against the live graph"),
					Module.PlanInPlaceImport(Files, Format, Fixture.Graph, nullptr, false, Unchanged, Error)
					&& Unchanged.Refusals.IsEmpty() && Unchanged.AddedEdges.IsEmpty() && Unchanged.RemovedEdges.IsEmpty());
			}
			Fixture.Graph->SetQuestlineID(UniqueID + TEXT("_Source"));
			FString ImportedPath;
			if (!TestTrue(TEXT("Import a separate new asset"), Module.ImportQuestline(Files, Format,
				TEXT("/Game/SimpleQuestAutomation/") + UniqueID + TEXT("_Imported"), nullptr, ImportedPath, Warnings, Error)))
			{
				AddError(Error);
				return false;
			}
			TStrongObjectPtr<UQuestlineGraph> Imported(LoadObject<UQuestlineGraph>(nullptr, *ImportedPath));
			if (!TestNotNull(TEXT("Open the imported asset"), Imported.Get())) return false;
			ON_SCOPE_EXIT
			{
				auto* Package = Imported->GetPackage();
				const FString File = FPackageName::LongPackageNameToFilename(Package->GetName(), FPackageName::GetAssetPackageExtension());
				ResetLoaders(Package);
				FAssetRegistryModule::PackageDeleted(Package);
				IFileManager::Get().Delete(*File);
				IFileManager::Get().DeleteDirectory(*FPaths::GetPath(File));
				Imported->Rename(nullptr, GetTransientPackage(), REN_DontCreateRedirectors | REN_DoNotDirty | REN_NonTransactional);
			};
			if (bDeactivated)
			{
				TArray<UQuestlineNode_Quest*> Containers;
				Imported->QuestlineEdGraph->GetNodesOfClass(Containers);
				auto** FoundReceiver = Containers.FindByPredicate([](const UQuestlineNode_Quest* Quest)
				{
					return Quest->NodeLabel.ToString() == TEXT("Receiver");
				});
				if (!TestTrue(TEXT("Find the imported receiver"), FoundReceiver && (*FoundReceiver)->GetInnerGraph())) return false;
				TArray<UQuestlineNode_Step*> Steps;
				(*FoundReceiver)->GetInnerGraph()->GetNodesOfClass(Steps);
				for (const auto& [Label, Input] : { TPair<FString, FName>{TEXT("StartOnDeactivation"), TEXT("Activate")},
					TPair<FString, FName>{TEXT("StopOnDeactivation"), TEXT("Deactivate")} })
				{
					auto** Step = Steps.FindByPredicate([&Label](const UQuestlineNode_Step* Candidate)
					{
						return Candidate->NodeLabel.ToString() == Label;
					});
					const auto* Pin = Step ? (*Step)->FindPin(Input, EGPD_Input) : nullptr;
					TestTrue(*FString::Printf(TEXT("%s keeps input %s"), *Label, *Input.ToString()),
						Pin && Pin->LinkedTo.Num() == 1 && Pin->LinkedTo[0]->PinType.PinCategory == TEXT("QuestDeactivated"));
				}
				return true;
			}

			const bool bA = PlaysEntryRoute(*this, *Imported, Solved, true, true, FString(), nullptr, true);
			const bool bB = PlaysEntryRoute(*this, *Imported, Solved, false, false, FString(), nullptr, true);
			return bA && bB;
		}

		Inner->GetSchema()->BreakSinglePinLink(OriginalPin, TargetInput);
		if (!TestTrue(TEXT("Swap which owner is represented by the only visible pin"),
			SetEntryExposure(*Entry, First->QuestGuid, false) && SetEntryExposure(*Entry, Second->QuestGuid, true))) return false;
		const bool bWired = Scenario.EndsWith(TEXT("Wired"));
		if (bWired && !TestTrue(TEXT("Second source already wired to the same target"),
			Inner->GetSchema()->TryCreateConnection(PinFor(*Second), TargetInput))) return false;

		FQuestInPlacePlan Plan, Applied;
		{
			const FScopedTransaction Transaction(FText::FromString(TEXT("Apply exported Entry signals")));
			if (!TestTrue(TEXT("Apply the original export through the Source Data pipeline"),
				Module.PlanInPlaceImport(Files, Format, Fixture.Graph, nullptr, false, Plan, Error)
				&& Module.ApplyInPlaceImport(Files, Format, Fixture.Graph, nullptr, false, false, Plan, Applied, Error)))
			{
				AddError(Error);
				return false;
			}
		}
		auto CheckOwner = [&](const UEdGraphPin* Expected)
		{
			const auto& Connections = Target->FindPinChecked(TEXT("Activate"))->LinkedTo;
			return Expected ? Connections.Num() == 1 && Connections[0] == Expected : Connections.IsEmpty();
		};
		TestTrue(TEXT("Apply replaces the same label with the right owner"), PinFor(*First) && CheckOwner(PinFor(*First)));
		TestTrue(TEXT("Undo Apply restores the original edit"), GEditor->UndoTransaction() && CheckOwner(bWired ? PinFor(*Second) : nullptr));
		TestTrue(TEXT("Redo Apply restores the exported signal and connection"), GEditor->RedoTransaction() && PinFor(*First) && CheckOwner(PinFor(*First)));
		TestTrue(TEXT("Import Outcome Pins can run again without reassigning the wire"), Import());
		const auto* Current = PinFor(*First);
		TestTrue(TEXT("The imported route remains on the first source when both are visible"), Current && CheckOwner(Current));
		return SaveAndPlay(true);
	}

	if (bDetails)
	{
		if (!TestTrue(TEXT("Hide the first source, then expose the second in Details"),
			SetEntryExposure(*Entry, First->QuestGuid, false) && SetEntryExposure(*Entry, Second->QuestGuid, true))) return false;
		CheckWire(false);
		TestTrue(TEXT("Undo both property edits"), GEditor->UndoTransaction() && GEditor->UndoTransaction());
		CheckWire(true);
		TestTrue(TEXT("Redo both property edits"), GEditor->RedoTransaction() && GEditor->RedoTransaction());
		CheckWire(false);
		SaveAndPlay(false);
		if (!TestTrue(TEXT("Show the original source again"), SetEntryExposure(*Entry, First->QuestGuid, true))) return false;
	}
	else if (Scenario == TEXT("ClearUnused"))
	{
		if (!TestTrue(TEXT("Clear unused pins through the Entry menu"), ExecuteEntryMenu(*Entry, TEXT("ClearUnusedIncomingPins")))) return false;
		CheckWire(true);
		TestTrue(TEXT("Undo Clear Unused"), GEditor->UndoTransaction());
		CheckWire(true);
		TestTrue(TEXT("Redo Clear Unused"), GEditor->RedoTransaction());
	}
	else
	{
		for (auto* Source : { First, Second })
		{
			Root->GetSchema()->BreakSinglePinLink(Source->FindPinChecked(Solved.GetTagName()), Receiver->FindPinChecked(TEXT("Activate")));
		}
		if (!TestTrue(TEXT("Import after unplugging both sources"), Import())) return false;
		CheckWire(false);
		TestTrue(TEXT("Undo Import while the sources are disconnected"), GEditor->UndoTransaction());
		CheckWire(true);
		TestTrue(TEXT("Redo Import while the sources are disconnected"), GEditor->RedoTransaction());
		CheckWire(false);
		if (!TestTrue(TEXT("Restore both sources and import them"),
			Wire(First, Solved.GetTagName(), Receiver) && Wire(Second, Solved.GetTagName(), Receiver) && Import())) return false;
		CheckWire(true);
		TestTrue(TEXT("Undo the second Import"), GEditor->UndoTransaction());
		CheckWire(false);
		TestTrue(TEXT("Redo the second Import"), GEditor->RedoTransaction());
	}
	CheckWire(true);
	return SaveAndPlay(true);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestRefreshLinkedPins, "SimpleQuest.GraphEditor.RefreshLinkedOutcomes", QuestGraphEditingTests::Flags)
bool FQuestRefreshLinkedPins::RunTest(const FString& Parameters)
{
	using namespace QuestGraphEditingTests;
	FCompileFixture Caller(*NewPackageName()), Library(*NewPackageName());
	auto* Graph = Caller.Graph->QuestlineEdGraph.Get();
	auto* Linked = AddNode<UQuestlineNode_LinkedQuestline>(*Graph);
	Linked->LinkedGraph = Library.Graph;
	const auto Outcome = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"), false);
	const auto OtherOutcome = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Victory"), false);
	if (!TestTrue(TEXT("Fixture outcomes available"), Outcome.IsValid() && OtherOutcome.IsValid())) return false;
	auto* FirstExit = AddNode<UQuestlineNode_Exit>(*Library.Graph->QuestlineEdGraph);
	auto* SecondExit = AddNode<UQuestlineNode_Exit>(*Library.Graph->QuestlineEdGraph);
	FirstExit->OutcomeTag = Outcome;
	SecondExit->OutcomeTag = OtherOutcome;
	Linked->RebuildOutcomePinsFromLinkedGraph();
	auto* Connected = Linked->FindPinChecked(Outcome.GetTagName());
	auto* Free = Linked->FindPinChecked(OtherOutcome.GetTagName());
	const FGuid ConnectedId = Connected->PinId;
	const FGuid FreeId = Free->PinId;
	auto* Destination = AddNode<UQuestlineNode_Step>(*Graph)->FindPinChecked(TEXT("Activate"));
	if (!TestTrue(TEXT("Linked exit is wired"), Graph->GetSchema()->TryCreateConnection(Connected, Destination))) return false;
	for (int32 Refresh = 0; Refresh < 2; ++Refresh)
	{
		Graph->GetSchema()->ReconstructNode(*Linked);
		Connected = Linked->FindPin(Outcome.GetTagName());
		Free = Linked->FindPin(OtherOutcome.GetTagName());
		TestTrue(TEXT("Connected exit keeps identity and edge before compile"),
			Connected && Connected->PinId == ConnectedId && !Connected->bOrphanedPin && Connected->LinkedTo.Contains(Destination));
		TestTrue(TEXT("Unconnected exit stays active before compile"), Free && Free->PinId == FreeId && !Free->bOrphanedPin);
	}
	Library.Graph->QuestlineEdGraph->RemoveNode(FirstExit);
	Graph->GetSchema()->ReconstructNode(*Linked);
	Connected = Linked->FindPin(Outcome.GetTagName());
	TestTrue(TEXT("A genuinely removed linked exit becomes stale"), Connected && Connected->bOrphanedPin);
	return true;
}

// REQ-NARRATIVE-GRAPH-EDITING. Explicit external Entry signals use the parent asset's compiled context.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestExternalEntryPlacements, "SimpleQuest.GraphEditor.ExternalEntryPlacements",
	QuestGraphEditingTests::Flags)
bool FQuestExternalEntryPlacements::RunTest(const FString&)
{
	using namespace QuestGraphEditingTests;
	FCompileFixture Parent(*NewPackageName()), Child(*NewPackageName());
	Parent.Graph->SetQuestlineID(TEXT("Parent_") + FGuid::NewGuid().ToString(EGuidFormats::Digits));
	Child.Graph->SetQuestlineID(TEXT("Child_") + FGuid::NewGuid().ToString(EGuidFormats::Digits));
	const auto Solved = FGameplayTag::RequestGameplayTag(TEXT("SimpleQuest.Outcome.Solved"));
	auto* Root = Parent.Graph->QuestlineEdGraph.Get();
	auto* Inner = Child.Graph->QuestlineEdGraph.Get();
	auto FindEntry = [](UEdGraph& Canvas)
	{
		TArray<UQuestlineNode_Entry*> Entries;
		Canvas.GetNodesOfClass(Entries);
		return Entries.Num() == 1 ? Entries[0] : nullptr;
	};
	auto Wire = [](UEdGraphNode& From, FName Output, UEdGraphNode& To, FName Input = TEXT("Activate"))
	{
		return From.GetSchema()->TryCreateConnection(From.FindPinChecked(Output, EGPD_Output), To.FindPinChecked(Input, EGPD_Input));
	};
	auto AddSource = [&](const TCHAR* Label)
	{
		auto* Source = AddNode<UQuestlineNode_Quest>(*Root);
		Source->NodeLabel = FText::FromString(Label);
		auto* SourceCanvas = Source->GetInnerGraph();
		auto* Work = AddNode<UQuestlineNode_Step>(*SourceCanvas);
		Work->NodeLabel = FText::FromString(TEXT("Work"));
		Work->ObjectiveClass = UCountingQuestObjective::StaticClass();
		auto* Exit = AddNode<UQuestlineNode_Exit>(*SourceCanvas);
		Exit->OutcomeTag = Solved;
		Source->RebuildOutcomePinsFromInnerGraph();
		return Wire(*FindEntry(*Root), TEXT("Entered"), *Source) && Wire(*FindEntry(*SourceCanvas), TEXT("Entered"), *Work)
			&& Wire(*Work, TEXT("Any Outcome"), *Exit, TEXT("Outcome")) ? Source : nullptr;
	};
	auto* First = AddSource(TEXT("FirstSource"));
	auto* Second = AddSource(TEXT("SecondSource"));
	if (!TestTrue(TEXT("Independent external sources expose the same named outcome"), First && Second)) return false;
	for (const TCHAR* Label : {TEXT("Left"), TEXT("Right")})
	{
		auto* Placement = AddNode<UQuestlineNode_LinkedQuestline>(*Root);
		Placement->NodeLabel = FText::FromString(Label);
		Placement->LinkedGraph = Child.Graph;
		Placement->RebuildOutcomePinsFromLinkedGraph();
		if (!TestTrue(TEXT("Both sources can enter either placement"),
			Wire(*First, Solved.GetTagName(), *Placement) && Wire(*Second, Solved.GetTagName(), *Placement))) return false;
	}

	FAssetRegistryModule::AssetCreated(Parent.Graph);
	ON_SCOPE_EXIT { FAssetRegistryModule::AssetDeleted(Parent.Graph); };
	auto* Entry = FindEntry(*Inner);
	if (!TestTrue(TEXT("Import the actual external connections"), Entry && ExecuteEntryMenu(*Entry, TEXT("ImportOutcomePins"))))
		return false;
	const FSoftObjectPath ParentPath(Parent.Graph);
	const auto* Signal = Entry->IncomingSignals.FindByPredicate([First, &ParentPath, Solved](const FIncomingSignalPinSpec& Candidate)
	{
		return Candidate.IsSource(ParentPath, First->QuestGuid, Solved);
	});
	if (!TestNotNull(TEXT("The imported signal belongs to the specified external asset and source"), Signal)) return false;
	auto* Target = AddNode<UQuestlineNode_Step>(*Inner);
	Target->NodeLabel = FText::FromString(TEXT("Target"));
	Target->ObjectiveClass = UCountingQuestObjective::StaticClass();
	auto* Outcome = Entry->FindActiveOutcomePin(*Signal);
	if (!TestTrue(TEXT("Target listens only for the qualified signal"),
		Outcome && Inner->GetSchema()->TryCreateConnection(Outcome, Target->FindPinChecked(TEXT("Activate"))))) return false;

	FQuestlineGraphCompiler Compiler;
	if (!TestTrue(TEXT("Compile the parent with both external Entry placements"), Compiler.Compile(Parent.Graph))) return false;
	for (const TCHAR* TargetPath : {TEXT("Left.Target"), TEXT("Right.Target")})
	{
		PlaysEntryRoute(*this, *Parent.Graph, Solved, true, true, FString(), nullptr, false, TargetPath);
		PlaysEntryRoute(*this, *Parent.Graph, Solved, false, false, FString(), nullptr, false, TargetPath);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestConditionUndo, "SimpleQuest.GraphEditor.ConditionPinUndo", QuestGraphEditingTests::Flags)
bool FQuestConditionUndo::RunTest(const FString& Parameters)
{
	using namespace QuestGraphEditingTests;
	FCompileFixture Fixture(*NewPackageName());
	auto* Graph = Fixture.Graph->QuestlineEdGraph.Get();
	auto* Marker = Graph->Nodes.Last().Get();
	auto* Editors = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
	Editors->OpenEditorForAsset(Fixture.Graph);
	ON_SCOPE_EXIT { Editors->CloseAllEditorsForAsset(Fixture.Graph); };
	auto View = SGraphEditor::FindGraphEditorForGraph(Graph);
	if (!TestTrue(TEXT("Quest graph view exists"), View.IsValid())) return false;
	auto Check = [this, Graph, Marker, &View](auto* Gate)
	{
		const int32 X = Marker->NodePosX;
		{
			const FScopedTransaction Move(INVTEXT("Move test marker"));
			Marker->Modify();
			Marker->NodePosX += 160;
		}
		Gate->AddConditionPin();
		TestNotNull(TEXT("Third condition added"), Gate->FindPin(TEXT("Condition_2")));
		TestTrue(TEXT("Undo add condition"), GEditor->UndoTransaction());
		TestNull(TEXT("Undo removes third condition"), Gate->FindPin(TEXT("Condition_2")));
		TestEqual(TEXT("Undo leaves preceding user action in place"), Marker->NodePosX, X + 160);
		if (!TestTrue(TEXT("Redo add condition"), GEditor->RedoTransaction())) return;
		if (!Gate->FindPin(TEXT("Condition_2"))) return;
		const auto* Schema = Graph->GetSchema();
		TArray<UEdGraphNode*> Sources;
		for (int32 Index = 0; Index < 3; ++Index)
		{
			auto* Source = AddNode<UQuestlineNode_PrerequisiteAnd>(*Graph);
			Sources.Add(Source);
			if (!TestTrue(TEXT("Each condition accepts a separate source"), Schema->TryCreateConnection(Source->FindPinChecked(TEXT("PrereqOut")),
				Gate->FindPinChecked(*FString::Printf(TEXT("Condition_%d"), Index))))) return;
		}
		FocusView(*View);
		View->GetGraphPanel()->Update();
		if (!TestTrue(TEXT("Remove the middle condition from the real pin menu"),
			VisitMenu(*View, Gate, Gate->FindPin(TEXT("Condition_1")), [](const FMultiBox& Menu)
			{
				for (const auto& Block : Menu.GetBlocks())
					if (Block->GetExtensionHook() == TEXT("RemoveConditionPin")) return Block->GetDirectActions().Execute();
				return false;
			}))) return;
		TestNull(TEXT("Only two conditions remain after removal"), Gate->FindPin(TEXT("Condition_2")));
		auto CheckSource = [this, Gate](const TCHAR* PinName, const UEdGraphNode* Source)
		{
			const auto* Pin = Gate->FindPin(PinName);
			TestTrue(PinName, Pin && Pin->LinkedTo.Num() == 1 && Pin->LinkedTo[0]->GetOwningNode() == Source);
		};
		CheckSource(TEXT("Condition_1"), Sources[2]);
		TestTrue(TEXT("Undo remove condition"), GEditor->UndoTransaction());
		TestNotNull(TEXT("Undo restores three conditions"), Gate->FindPin(TEXT("Condition_2")));
		CheckSource(TEXT("Condition_0"), Sources[0]);
		CheckSource(TEXT("Condition_1"), Sources[1]);
		CheckSource(TEXT("Condition_2"), Sources[2]);
		TestTrue(TEXT("Redo remove condition"), GEditor->RedoTransaction());
		TestNull(TEXT("Redo removes third pin"), Gate->FindPin(TEXT("Condition_2")));
		CheckSource(TEXT("Condition_1"), Sources[2]);
	};
	Check(AddNode<UQuestlineNode_PrerequisiteAnd>(*Graph));
	Check(AddNode<UQuestlineNode_PrerequisiteOr>(*Graph));
	return true;
}

#endif

// SPDX-License-Identifier: MIT

#if WITH_DEV_AUTOMATION_TESTS

#include "Layout/Children.h"
#include "Tests/QuestGraphFixture.h"
#include "Tests/QuestEditingTestNode.h"
#include "EdGraphSchema_K2.h"
#include "Engine/Blueprint.h"
#include "Framework/Commands/GenericCommands.h"
#include "Framework/Commands/InputBindingManager.h"
#include "GraphEditorActions.h"
#include "HAL/PlatformApplicationMisc.h"
#include "K2Node_IfThenElse.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Misc/EngineVersionComparison.h"
#include "Nodes/QuestlineNode_Quest.h"
#include "Nodes/QuestlineNode_Entry.h"
#include "Nodes/QuestlineNode_Exit.h"
#include "Nodes/QuestlineNode_LinkedQuestline.h"
#include "Nodes/Prerequisites/QuestlineNode_PrerequisiteAnd.h"
#include "Nodes/Prerequisites/QuestlineNode_PrerequisiteOr.h"
#include "Algo/AllOf.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "EdGraphNode_Comment.h"
#include "Editor.h"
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
#include "SGraphPanel.h"
#include "SGraphNode.h"
#include "SGraphPin.h"
#include "ScopedTransaction.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "ToolMenu.h"
#include "ToolMenus.h"
#include "Utilities/ScopedFixtureGameplayTags.h"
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

#include "Tests/QuestGraphCreationTestSupport.h"
#include "Tests/QuestEditorCommandTestSupport.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestGraphSelectionContext, "SimpleQuest.GraphEditor.SelectionIsPerGraph", QuestGraphEditingTests::Flags)
bool FQuestGraphSelectionContext::RunTest(const FString& Parameters)
{
	using namespace QuestGraphEditingTests;
	FGraphFixture First(*NewPackageName()), Second(*NewPackageName());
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
	FGraphFixture Fixture(*PackageName);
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
		// The graph fixture retires the original graph. Its separately loaded copy must be retired too.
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
	FGraphFixture Quest(*NewPackageName());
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
		auto CheckAlignment = [&](SGraphEditor& View, const FUICommandList& Commands, UEdGraphNode* A, UEdGraphNode* B)
		{
			Select(View, A, B);
			A->NodePosY = 64;
			B->NodePosY = 384;
			if (!TestTrue(TEXT("The graph executes native Align Top"), Commands.TryExecuteAction(GraphCommands.AlignNodesTop.ToSharedRef()))) return;
			TestEqual(TEXT("Align Top puts both nodes at one height"), A->NodePosY, B->NodePosY);
			TestTrue(TEXT("Undo restores the initial heights"), GEditor->UndoTransaction() && A->NodePosY == 64 && B->NodePosY == 384);
			TestTrue(TEXT("Redo restores the aligned heights"), GEditor->RedoTransaction() && A->NodePosY == B->NodePosY);
		};
		CheckAlignment(*Native, *Reference.Commands, BranchA, BranchB);
		CheckAlignment(*Story, *Actual.Commands, Steps[0], Steps[1]);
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
		UEdGraphNode* Source = Output->GetOwningNode();
		const FVector2f OriginalPosition(Source->NodePosX, Source->NodePosY);
		const FVector2f MovedPosition = OriginalPosition + FVector2f(64, 32);
		const auto MoveNode = [&]
		{
			const FScopedTransaction Move(INVTEXT("Move a graph node"));
			SGraphNode::FNodeSet MovedNodes;
			Node->MoveTo(MovedPosition, MovedNodes);
		};
		MoveNode();
		const auto At = [Source](const FVector2f& Position)
		{
			return Source->NodePosX == Position.X && Source->NodePosY == Position.Y;
		};
		if (!TestTrue(TEXT("Moving through the native graph widget changes the model"), At(MovedPosition))) return;
		const FPointerEvent AltClick(0, Where, Where, {EKeys::LeftMouseButton}, EKeys::LeftMouseButton, 0.f,
			FModifierKeysState(false, false, false, false, true, false, false, false, false));
		Pin->OnPinMouseDown(Pin->GetCachedGeometry(), AltClick);
		const auto Connected = [&] { return Output->LinkedTo.Contains(Input) && Input->LinkedTo.Contains(Output); };
		const auto Disconnected = [&] { return !Output->LinkedTo.Contains(Input) && !Input->LinkedTo.Contains(Output); };
		TestTrue(TEXT("Alt+click disconnects both ends"), Disconnected());
		TestFalse(TEXT("The schema refuses an invalid wire without adding an undo step"), Graph->GetSchema()->TryCreateConnection(Output, Output));
		const int32 Before = Graph->Nodes.Num();
		TestTrue(TEXT("The first Undo restores the wire only"), GEditor->UndoTransaction() && Connected() && At(MovedPosition));
		TestTrue(TEXT("The second Undo restores the position only"), GEditor->UndoTransaction() && Connected() && At(OriginalPosition));
		TestTrue(TEXT("The first Redo repeats the move only"), GEditor->RedoTransaction() && Connected() && At(MovedPosition));
		TestTrue(TEXT("The second Redo detaches both ends without moving the node"), GEditor->RedoTransaction()
			&& Disconnected() && At(MovedPosition) && Graph->Nodes.Num() == Before);
		if (!TestTrue(TEXT("Restore the original wire and position for reroute"), GEditor->UndoTransaction()
			&& GEditor->UndoTransaction() && Connected() && At(OriginalPosition))) return;
		{
			const FScopedTransaction Group(INVTEXT("Move the node and disconnect it as one edit"));
			MoveNode();
			Graph->GetSchema()->BreakSinglePinLink(Output, Input);
		}
		TestTrue(TEXT("The grouped edit moves the node and detaches both ends"), At(MovedPosition) && Disconnected());
		TestTrue(TEXT("One native Undo restores the entire grouped edit"), GEditor->UndoTransaction() && At(OriginalPosition)
			&& Connected() && Graph->Nodes.Num() == Before);
		TestTrue(TEXT("One native Redo repeats the entire grouped edit"), GEditor->RedoTransaction() && At(MovedPosition)
			&& Disconnected() && Graph->Nodes.Num() == Before);
		if (!TestTrue(TEXT("Restore the original node and wire after the grouped edit"), GEditor->UndoTransaction()
			&& At(OriginalPosition) && Connected())) return;
		Graph->GetSchema()->OnPinConnectionDoubleCicked(Output, Input, Where);
		const auto ViaReroute = [&]
		{
			return Graph->Nodes.Num() == Before + 1 && Disconnected()
				&& Output->LinkedTo.Num() == 1 && Input->LinkedTo.Num() == 1
				&& Output->LinkedTo[0]->GetOwningNode() == Input->LinkedTo[0]->GetOwningNode();
		};
		TestTrue(TEXT("Double-click splits the wire through one reroute"), ViaReroute());
		TestTrue(TEXT("Undo rerouting restores the original wire"), GEditor->UndoTransaction() && Connected() && Graph->Nodes.Num() == Before);
		TestTrue(TEXT("Redo reconstructs both parts of the reroute"), GEditor->RedoTransaction() && ViaReroute());
		TestTrue(TEXT("Restore the original wire after the comparison"), GEditor->UndoTransaction() && Connected());
		View.ClearSelectionSet();
		View.SetNodeSelection(Source, true);
		FMenuSnapshot Menu;
		if (!TestTrue(TEXT("The node menu can disconnect the wire"), Menu.Read(View, Source) && Menu.Commands
			&& Menu.Commands->TryExecuteAction(FGraphEditorCommands::Get().BreakNodeLinks.ToSharedRef()))) return;
		TestTrue(TEXT("The menu command detaches both ends"), Disconnected());
		TestTrue(TEXT("Undo the menu command restores both ends"), GEditor->UndoTransaction() && Connected());
		TestTrue(TEXT("Redo the menu command detaches both ends"), GEditor->RedoTransaction() && Disconnected());
		TestTrue(TEXT("Restore the link for the rest of the comparison"), GEditor->UndoTransaction() && Connected());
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
		const FString FirstName = TEXT("Name=\"") + A->GetName() + TEXT("\"");
		const FString SecondName = TEXT("Name=\"") + B->GetName() + TEXT("\"");
		// Windows can briefly deny access to the shared clipboard. Retry only while the graph is unchanged.
		for (int32 Attempt = 0; Attempt < 6 && Graph->Nodes.Num() == Before; ++Attempt)
		{
			if (Attempt > 0) FPlatformProcess::SleepNoStats(0.03f);
			if (!TestTrue(TEXT("Copy selected nodes"), Menu.Commands->TryExecuteAction(Generic.Copy.ToSharedRef()))) return;
			FString Contents;
			FPlatformApplicationMisc::ClipboardPaste(Contents);
			if (Contents.Contains(FirstName) && Contents.Contains(SecondName)) Press(View, EKeys::V, true);
		}
		if (!TestEqual(TEXT("Paste adds two nodes"), Graph->Nodes.Num(), Before + 2)) return;
		const auto Copies = View.GetSelectedNodes();
		if (!TestTrue(TEXT("Paste selects only the two new nodes"), Copies.Num() == 2 && !Copies.Contains(A) && !Copies.Contains(B))) return;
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
		TestTrue(TEXT("Undo Delete restores those exact pasted nodes"),
			GEditor->UndoTransaction() && Graph->Nodes.Num() == Before + 2 && Algo::AllOf(Copies, [Graph](UObject* Node)
				{ return Graph->Nodes.Contains(Cast<UEdGraphNode>(Node)); }));
		TestTrue(TEXT("Redo Delete removes the restored pair"), GEditor->RedoTransaction() && Graph->Nodes.Num() == Before);
		Select(View, A, B);
		Press(View, EKeys::D, true);
		TestEqual(TEXT("Duplicate creates a pair"), Graph->Nodes.Num(), Before + 2);
		const auto Duplicates = View.GetSelectedNodes();
		TestTrue(TEXT("Undo duplicate"), GEditor->UndoTransaction());
		TestEqual(TEXT("Undo recovers the original graph"), Graph->Nodes.Num(), Before);
		const bool bRedone = GEditor->RedoTransaction();
		TestTrue(TEXT("Redo restores both duplicated identities"), bRedone && Graph->Nodes.Num() == Before + 2
			&& Duplicates.Num() == 2 && Algo::AllOf(Duplicates, [Graph](UObject* Node)
				{ return Graph->Nodes.Contains(Cast<UEdGraphNode>(Node)); }));
		TestTrue(TEXT("Undo leaves the original graph for read-only checks"), GEditor->UndoTransaction() && Graph->Nodes.Num() == Before);
	};
	CheckClipboard(*Native, BranchA, BranchB);
	CheckClipboard(*Story, Steps[0], Steps[1]);

	const auto CheckReadOnly = [&, this](SGraphEditor& View, UEdGraphNode* A, UEdGraphNode* B,
		UEdGraphPin* Output, UEdGraphPin* Input)
	{
		Select(View, A, B);
		FMenuSnapshot OpenMenu;
		TArray<bool> Enabled;
		if (!TestTrue(TEXT("The existing node menu has editing commands"), OpenMenu.Read(View, A) && OpenMenu.Commands))
			return Enabled;

		UEdGraph* Graph = View.GetCurrentGraph();
		const int32 Before = Graph->Nodes.Num();
		const FIntPoint BeforePosition(B->NodePosX, B->NodePosY);
		Graph->bEditable = false;
		ON_SCOPE_EXIT { Graph->bEditable = true; };
#if !UE_VERSION_OLDER_THAN(5, 8, 0)
		View.GetGraphPanel()->UpdateAllAttributes();
#endif
		for (const auto& Command : {Generic.Copy, Generic.Cut, Generic.Delete, Generic.Duplicate, GraphCommands.BreakNodeLinks})
		{
			const bool bCopy = Command == Generic.Copy;
			Enabled.Add(OpenMenu.Commands->CanExecuteAction(Command.ToSharedRef()));
			if (!bCopy) OpenMenu.Commands->TryExecuteAction(Command.ToSharedRef());
		}

		Press(View, EKeys::Delete);
		Press(View, EKeys::D, true);
		TestEqual(TEXT("A menu opened before the graph became read-only cannot change its nodes"), Graph->Nodes.Num(), Before);
		TestTrue(TEXT("Read-only preserves the original edge"), Output->LinkedTo.Contains(Input));
		TestTrue(TEXT("Read-only preserves layout and selection"), FIntPoint(B->NodePosX, B->NodePosY) == BeforePosition
			&& View.GetSelectedNodes().Contains(A) && View.GetSelectedNodes().Contains(B));
		return Enabled;
	};
	const auto ReferenceReadOnly = CheckReadOnly(*Native, BranchA, BranchB, K2Output, BranchB->GetExecPin());
	const auto StoryReadOnly = CheckReadOnly(*Story, Steps[0], Steps[1], QuestOutput, QuestInput);
	TestTrue(TEXT("Live read-only changes match the stock Blueprint for Copy, Cut, Delete, Duplicate and Break Links"),
		ReferenceReadOnly.Num() == 5 && StoryReadOnly == ReferenceReadOnly);
#if !UE_VERSION_OLDER_THAN(5, 8, 0)
	Story->GetGraphPanel()->UpdateAllAttributes();
	Native->GetGraphPanel()->UpdateAllAttributes();
#endif

	// A custom toolkit may bind the same chord as the quest panel. Feed the real UE panel.
	{
		FGraphFixture Custom(*NewPackageName());
		auto* Graph = Custom.Graph->QuestlineEdGraph.Get();
		TArray<UQuestlineNode_Step*> CustomSteps;
		Graph->GetNodesOfClass(CustomSteps);
		const auto Count = Graph->Nodes.Num();
		int32 Calls = 0;
		SGraphEditor::FGraphEditorEvents Events;
		Events.OnSpawnNodeByShortcutAtLocation.BindLambda([&Calls](FInputChord Chord, const FVector2f&)
		{
			if (Chord.Key != EKeys::W) return FReply::Unhandled();
			++Calls;
			return FReply::Handled();
		});
		auto Panel = SNew(SQuestlineGraphPanel, Graph, TSharedPtr<FUICommandList>{}).GraphEvents(Events);
		auto* Canvas = Panel->GetGraphEditor()->GetGraphPanel();
		Canvas->Update();
		Canvas->OnBeginMakingConnection(CustomSteps[0]->FindPinChecked(TEXT("Any Outcome")));
		Canvas->OnKeyDown(Canvas->GetCachedGeometry(), FKeyEvent(EKeys::W, FModifierKeysState(), 0, false, 0, 0));
		Canvas->OnStopMakingConnection(true);
		TestEqual(TEXT("The supplied editor handles the chord once"), Calls, 1);
		TestEqual(TEXT("A consumed shortcut does not spawn a second node"), Graph->Nodes.Num(), Count);

		// Menu selection happens after the drag operation has ended. Only UE's FromPin survives.
		UQuestlineGraphSchema::ClearActiveDragFromPin();
		UEdGraphPin* Source = CustomSteps[0]->FindPinChecked(TEXT("Any Outcome"));
		FGraphContextMenuBuilder Menu(Graph);
		Menu.FromPin = Source;
		Graph->GetSchema()->GetGraphContextActions(Menu);
		bool bObserved = false;
		const FDelegateHandle Observer = Graph->AddOnGraphChangedHandler(FOnGraphChanged::FDelegate::CreateLambda(
			[&](const FEdGraphEditAction& Change)
			{
				if (Change.Action & GRAPHACTION_AddNode)
					bObserved |= UQuestlineGraphSchema::GetActiveDragFromPin() == Source;
			}));
		auto Action = Menu.GetAction(0).Actions[0];
		auto* Added = Action->PerformAction(Graph, Source, FVector2f(512, 128), false);
		Graph->RemoveOnGraphChangedHandler(Observer);
		TestNotNull(TEXT("A real schema action produced a node"), Added);
		TestTrue(TEXT("A post-drop graph listener sees the source during insertion"), bObserved);
		TestNull(TEXT("The next action cannot inherit the pin"), UQuestlineGraphSchema::GetActiveDragFromPin());
	}
	FocusView(*Story);
	{
		const auto Window = SNew(SWindow);
		FSlateWindowElementList Elements(Window);
		const FSlateRect Clip(0, 0, 200, 200);
		TUniquePtr<FConnectionDrawingPolicy> Policy(QuestGraph->GetSchema()->CreateConnectionDrawingPolicy(
			0, 1, 1.f, Clip, Elements, QuestGraph));
		if (!Policy) return false;
		Policy->DrawPreviewConnector(Story->GetCachedGeometry(), FVector2f(1, 1), FVector2f(150, 150), QuestOutput);
		TestTrue(TEXT("A drawing preview supplies the legacy source pin"), UQuestlineGraphSchema::GetActiveDragFromPin() == QuestOutput);
		UQuestlineGraphSchema::ClearActiveDragFromPin();
	}
	UQuestlineGraphSchema::SetActiveDragFromPin(QuestOutput);
	TestTrue(TEXT("The caller can read its drag"), UQuestlineGraphSchema::GetActiveDragFromPin() == QuestOutput);
	FocusView(*Native);
	TestNull(TEXT("Changing tabs retires the legacy drag"), UQuestlineGraphSchema::GetActiveDragFromPin());
	UQuestlineGraphSchema::ClearActiveDragFromPin();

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
	FGraphFixture First(*NewPackageName()), Second(*NewPackageName());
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
	if (!TestEqual(TEXT("Cannot offer a wire across different assets"),
		Schema->CanCreateConnection(Here, There).Response, CONNECT_RESPONSE_DISALLOW)) return false;
	TestFalse(TEXT("A dropped wire cannot change the other asset"), Schema->TryCreateConnection(Here, There));
	TestFalse(TEXT("Target pin in other asset retains its state"), There->LinkedTo.Contains(Here));
	if (There->LinkedTo.Contains(Here)) Here->BreakLinkTo(There);
	// A definition in another asset belongs to the extension. The toolkit must not swallow the command.
    Unique->ExternalTarget = GraphB;
    FocusView(*View);
    View->ClearSelectionSet();
    View->SetNodeSelection(Unique, true);
    FMenuSnapshot External;
    if (!TestTrue(TEXT("Read external definition menu"), External.Read(*View, Unique))) return false;
    const auto Definition = FGraphEditorCommands::Get().GoToDefinition.ToSharedRef();
    TestTrue(TEXT("Execute Go To Definition on the extension"),
        External.Commands && External.Commands->TryExecuteAction(Definition));
    TestEqual(TEXT("The extension owns its foreign definition exactly once"), Unique->Jumps, 1);
    TestTrue(TEXT("Foreign graph stays in its original editor"),
        SGraphEditor::FindGraphEditorForGraph(GraphB) == Other);
    // Returning a target is not consent to substitute the toolkit's navigation for the node's.
    Unique->ExternalTarget = Second.Graph;
    FocusView(*View);
    TestTrue(TEXT("Execute Go To Definition with an asset target"), External.Commands && External.Commands->TryExecuteAction(Definition));
    TestEqual(TEXT("The extension owns its asset definition exactly once"), Unique->Jumps, 2);
    Unique->ExternalTarget = Graph;
    FocusView(*View);
    TestTrue(TEXT("Execute Go To Definition with a local graph target"), External.Commands && External.Commands->TryExecuteAction(Definition));
    TestEqual(TEXT("A local target alone does not override the extension"), Unique->Jumps, 3);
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

// REQ-NARRATIVE-GRAPH-EDITING. Closing the viewport must not discard the graph or its navigation history.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestGraphReopenViewport, "SimpleQuest.GraphEditor.ReopenViewport",
	QuestGraphEditingTests::Flags)
bool FQuestGraphReopenViewport::RunTest(const FString&)
{
	using namespace QuestGraphEditingTests;
	FGraphFixture Fixture(*NewPackageName());
	auto* Root = Fixture.Graph->QuestlineEdGraph.Get();
	auto* Inner = AddNode<UQuestlineNode_Quest>(*Root)->GetInnerGraph();
	auto* Assets = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
	if (!TestTrue(TEXT("Open the asset editor"), Assets->OpenEditorForAsset(Fixture.Graph))) return false;
	ON_SCOPE_EXIT { Assets->CloseAllEditorsForAsset(Fixture.Graph); };
	auto* Instance = Assets->FindEditorForAsset(Fixture.Graph, false);
	if (!TestTrue(TEXT("The questline toolkit owns the viewport"),
		Instance && Instance->GetEditorName() == TEXT("QuestlineGraphEditor"))) return false;
	auto* Toolkit = static_cast<FQuestlineGraphEditor*>(Instance);
	auto Tabs = Toolkit->GetAssociatedTabManager();
	const FTabId TabId(FName(TEXT("QuestlineGraphEditor_GraphViewport")));
	if (!TestTrue(TEXT("Show the graph viewport"), Tabs && Tabs->TryInvokeTab(TabId).IsValid())) return false;
	auto ViewInTab = [&](UEdGraph* Expected) -> TSharedPtr<SGraphEditor>
	{
		auto Tab = Tabs->FindExistingLiveTab(TabId);
		if (!Tab) return nullptr;
		TArray<TSharedRef<SWidget>> Widgets{Tab->GetContent()};
		while (!Widgets.IsEmpty())
		{
			const auto Widget = Widgets.Pop();
			if (Widget->GetType() == TEXT("SGraphEditor"))
			{
				auto View = StaticCastSharedRef<SGraphEditor>(Widget);
				if (View->GetCurrentGraph() == Expected) return View;
			}
			FChildren* Children = Widget->GetChildren();
			for (int32 Index = 0; Index < Children->Num(); ++Index)
				Widgets.Add(Children->GetChildAt(Index));
		}
		return nullptr;
	};
	auto Reopen = [&]
	{
		auto Tab = Tabs->FindExistingLiveTab(TabId);
		if (!Tab) return false;
		Tab->RequestCloseTab();
		Tab.Reset();
		if (Tabs->FindExistingLiveTab(TabId)) return false;
		return Tabs->TryInvokeTab(TabId).IsValid();
	};
	Toolkit->NavigateTo(Inner);
	auto NestedView = ViewInTab(Inner);
	if (!TestTrue(TEXT("The initial nested graph is in the live tab"), NestedView.IsValid())) return false;
	Press(*NestedView, EKeys::LeftBracket, true);
	NestedView.Reset();
	if (!TestTrue(TEXT("Back opens the root with the nested graph in Forward history"), ViewInTab(Root).IsValid())) return false;
	if (!TestTrue(TEXT("Close and reopen the root viewport"), Reopen())) return false;
	auto RootView = ViewInTab(Root);
	if (!TestTrue(TEXT("The reopened tab contains the root graph"), RootView.IsValid())) return false;
	Press(*RootView, EKeys::RightBracket, true);
	RootView.Reset();
	if (!TestTrue(TEXT("Forward still finds the nested graph after tab reopen"), ViewInTab(Inner).IsValid())) return false;
	if (!TestTrue(TEXT("Close and reopen the nested viewport"), Reopen())) return false;
	NestedView = ViewInTab(Inner);
	if (!TestTrue(TEXT("The reopened tab restores the current nested graph"), NestedView.IsValid())) return false;
	Press(*NestedView, EKeys::LeftBracket, true);
	return TestTrue(TEXT("Back still returns to the root graph"), ViewInTab(Root).IsValid());
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestPasteSignals, "SimpleQuest.GraphEditor.PasteRemapsLocalSignals", QuestGraphEditingTests::Flags)
bool FQuestPasteSignals::RunTest(const FString& Parameters)
{
	using namespace QuestGraphEditingTests;
	FGraphFixture Fixture(*NewPackageName()), Target(*NewPackageName());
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
	auto* SourcePin = Entries[0]->FindPin(TEXT("Any (Source)"));
	if (!TestNotNull(TEXT("Refresh exposes the source-qualified entry pin"), SourcePin)) return false;
	if (!TestTrue(TEXT("Source-qualified entry leads to a destination"),
		Inner->GetInnerGraph()->GetSchema()->TryCreateConnection(SourcePin, Destination->FindPinChecked(TEXT("Activate"))))) return false;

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

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestRefreshLinkedPins, "SimpleQuest.GraphEditor.RefreshLinkedOutcomes", QuestGraphEditingTests::Flags)
bool FQuestRefreshLinkedPins::RunTest(const FString& Parameters)
{
	using namespace QuestGraphEditingTests;
	FGraphFixture Caller(*NewPackageName()), Library(*NewPackageName());
	auto* Graph = Caller.Graph->QuestlineEdGraph.Get();
	auto* Linked = AddNode<UQuestlineNode_LinkedQuestline>(*Graph);
	Linked->LinkedGraph = Library.Graph;
	FGameplayTag Outcome, OtherOutcome;
	const FScopedFixtureGameplayTags Outcomes(TEXT("SimpleQuest"), TEXT("SimpleQuest"),
		{{Outcome, TEXT("SimpleQuest.Outcome.RefreshConnected")}, {OtherOutcome, TEXT("SimpleQuest.Outcome.RefreshFree")}});
	if (!TestTrue(TEXT("Fixture outcomes available"), Outcome.IsValid() && OtherOutcome.IsValid())) return false;
	auto* FirstExit = AddNode<UQuestlineNode_Exit>(*Library.Graph->QuestlineEdGraph);
	auto* SecondExit = AddNode<UQuestlineNode_Exit>(*Library.Graph->QuestlineEdGraph);
	FirstExit->OutcomeTag = Outcome;
	SecondExit->OutcomeTag = OtherOutcome;
	Linked->RebuildOutcomePinsFromLinkedGraph();
	auto* Connected = Linked->FindPin(Outcome.GetTagName());
	auto* Free = Linked->FindPin(OtherOutcome.GetTagName());
	if (!TestTrue(TEXT("Both linked outcomes are exposed"), Connected && Free)) return false;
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

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FQuestConditionUndo, "SimpleQuest.GraphEditor.ConditionPinUndo", QuestGraphEditingTests::Flags)
bool FQuestConditionUndo::RunTest(const FString& Parameters)
{
	using namespace QuestGraphEditingTests;
	FGraphFixture Fixture(*NewPackageName());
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
		if (!TestNotNull(TEXT("Redo restores the third condition"), Gate->FindPin(TEXT("Condition_2")))) return;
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

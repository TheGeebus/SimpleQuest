// SPDX-License-Identifier: MIT
#include "Toolkit/QuestGraphEditing.h"
#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphSchema.h"
#include "EdGraphUtilities.h"
#include "Framework/Commands/GenericCommands.h"
#include "GraphEditorActions.h"
#include "HAL/PlatformApplicationMisc.h"
#include "Nodes/QuestlineNode_Entry.h"
#include "Nodes/QuestlineNode_Quest.h"
#include "Quests/QuestlineGraph.h"
#include "SGraphPanel.h"
#include "SGraphNode.h"
#include "SimpleQuestLog.h"
#include "ScopedTransaction.h"
#include "ToolMenu.h"

#define LOCTEXT_NAMESPACE "SimpleQuestGraphEditing"

namespace
{
	void CollectCopiedIdentities(UEdGraphNode* Node, bool bDuplicatedAsset, TMap<FGuid, FGuid>& Identities,
		TArray<UQuestlineNode_Entry*>& Entries)
	{
		if (!Node) return;
		if (auto* QuestNode = Cast<UQuestlineNodeBase>(Node))
		{
			const FGuid Previous = bDuplicatedAsset ? QuestNode->FinalizeAssetDuplicateIdentity() : QuestNode->TakePrePasteQuestGuid();
			if (Previous.IsValid()) Identities.Add(Previous, QuestNode->QuestGuid);
		}
		if (bDuplicatedAsset) Node->CreateNewGuid();
		if (auto* Entry = Cast<UQuestlineNode_Entry>(Node)) Entries.Add(Entry);
		if (auto* Quest = Cast<UQuestlineNode_Quest>(Node))
		{
			if (const UEdGraph* Inner = Quest->GetInnerGraph())
			{
				for (UEdGraphNode* Child : Inner->Nodes) CollectCopiedIdentities(Child, bDuplicatedAsset, Identities, Entries);
			}
		}
	}

	struct FLayoutCommand
	{
		TSharedPtr<FUICommandInfo> Command;
		void (SGraphEditor::*Execute)();
	};

	struct FLayoutGroup
	{
		FName Name;
		FText Label;
		TArray<FLayoutCommand> Commands;
	};

	// Use the editor's sections for organization and the same native operations
	// for the keyboard and the node menu. SGraphEditor already maps Straighten.
	TArray<FLayoutGroup> LayoutGroups()
	{
		const auto& C = FGraphEditorCommands::Get();
		return {
			{TEXT("EdGraphSchemaAlignment"), NSLOCTEXT("SimpleQuestEditor", "AlignHeader", "Align"), {
				{C.AlignNodesTop, &SGraphEditor::OnAlignTop}, {C.AlignNodesMiddle, &SGraphEditor::OnAlignMiddle},
				{C.AlignNodesBottom, &SGraphEditor::OnAlignBottom}, {C.AlignNodesLeft, &SGraphEditor::OnAlignLeft},
				{C.AlignNodesCenter, &SGraphEditor::OnAlignCenter}, {C.AlignNodesRight, &SGraphEditor::OnAlignRight},
				{C.StraightenConnections, nullptr}}},
			{TEXT("EdGraphSchemaDistribution"), NSLOCTEXT("SimpleQuestEditor", "DistributionHeader", "Distribution"), {
				{C.DistributeNodesHorizontally, &SGraphEditor::OnDistributeNodesH},
				{C.DistributeNodesVertically, &SGraphEditor::OnDistributeNodesV}}},
			{TEXT("EdGraphSchemaStack"), NSLOCTEXT("SimpleQuestEditor", "StackHeader", "Stack"), {
				{C.StackNodesHorizontally, &SGraphEditor::OnStackNodesH}, {C.StackNodesVertically, &SGraphEditor::OnStackNodesV}}}
		};
	}
}

void FQuestGraphEditing::RemapDuplicatedAsset(UQuestlineGraph& Asset)
{
	if (!Asset.QuestlineEdGraph) return;
	TMap<FGuid, FGuid> Identities;
	TArray<UQuestlineNode_Entry*> Entries;
	for (UEdGraphNode* Node : Asset.QuestlineEdGraph->Nodes) CollectCopiedIdentities(Node, true, Identities, Entries);
	for (auto* Entry : Entries) Entry->RemapLocalIncomingSources(Identities);
}

void FQuestGraphEditing::PopulateMenu(UToolMenu* Menu, const UGraphNodeContextMenuContext& Context)
{
	if (!Context.Node || Context.Pin) return; // The native graph editor owns pin and wire menus.
	const auto& G = FGenericCommands::Get();
	const auto& C = FGraphEditorCommands::Get();
	auto& Actions = Menu->FindOrAddSection("EdGraphSchemaNodeActions", LOCTEXT("Actions", "Node Actions"));
	if (!Context.bIsDebugging && UQuestlineNodeBase::CanEditInGraph(Context.Node))
	{
		for (const auto& Command : {G.Delete, G.Cut, G.Copy, G.Duplicate, C.ReconstructNodes, C.BreakNodeLinks, G.Rename})
			Actions.AddMenuEntry(Command);
		auto& Organization = Menu->FindOrAddSection("EdGraphSchemaOrganization", LOCTEXT("Organization", "Organization"));
		Organization.AddSubMenu("Alignment", LOCTEXT("Alignment", "Alignment"), FText(),
			FNewToolMenuDelegate::CreateLambda([](UToolMenu* SubMenu)
			{
				for (const auto& Group : LayoutGroups())
				{
					auto& Section = SubMenu->AddSection(Group.Name, Group.Label);
					for (const auto& Action : Group.Commands) Section.AddMenuEntry(Action.Command);
				}
			}));
	}
	else Actions.AddMenuEntry(G.Copy);
	if (Context.Node->CanJumpToDefinition()) Actions.AddMenuEntry(C.GoToDefinition);
}

void FQuestGraphEditing::Bind(const TSharedRef<FUICommandList>& Commands)
{
	const auto& G = FGenericCommands::Get();
	const auto& C = FGraphEditorCommands::Get();
	const auto Editable = FCanExecuteAction::CreateSP(this, &FQuestGraphEditing::CanEdit);
	for (auto [Command, Op] : {TPair<TSharedPtr<FUICommandInfo>, EOperation>{G.Copy, EOperation::Copy},
		{G.Cut, EOperation::Cut}, {G.Delete, EOperation::Delete}})
	{
		Commands->MapAction(Command, FExecuteAction::CreateSP(this, &FQuestGraphEditing::CopyOrRemove, Op),
			FCanExecuteAction::CreateSP(this, &FQuestGraphEditing::CanUseSelection, Op));
	}
	Commands->MapAction(G.SelectAll, FExecuteAction::CreateSP(View, &SGraphEditor::SelectAllNodes));
	Commands->MapAction(G.Paste, FExecuteAction::CreateSP(this, &FQuestGraphEditing::Paste),
		FCanExecuteAction::CreateSP(this, &FQuestGraphEditing::CanPaste));
	Commands->MapAction(G.Duplicate, FExecuteAction::CreateSP(this, &FQuestGraphEditing::Duplicate),
		FCanExecuteAction::CreateSPLambda(this, [this] { return CanEdit() && CanUseSelection(EOperation::Copy); }));
	Commands->MapAction(G.Rename, FExecuteAction::CreateSP(this, &FQuestGraphEditing::Rename),
		FCanExecuteAction::CreateSP(this, &FQuestGraphEditing::CanRename));
	Commands->MapAction(C.CreateComment, FExecuteAction::CreateSP(this, &FQuestGraphEditing::CreateComment), Editable);
	Commands->MapAction(C.GoToDefinition, FExecuteAction::CreateSPLambda(this, [this]
	{
		auto* Node = CastChecked<UEdGraphNode>(*View->GetSelectedNodes().CreateConstIterator());
		if (Navigate.IsBound()) Navigate.Execute(Node);
		else Node->JumpToDefinition();
	}), FCanExecuteAction::CreateSPLambda(this, [this]
	{
		const auto& Selected = View->GetSelectedNodes();
		const auto* Node = Selected.Num() == 1 ? Cast<UEdGraphNode>(*Selected.CreateConstIterator()) : nullptr;
		return Node && Node->CanJumpToDefinition();
	}));
	for (const auto& Group : LayoutGroups())
		for (const auto& Action : Group.Commands)
			if (Action.Execute) Commands->MapAction(Action.Command, FExecuteAction::CreateSP(View, Action.Execute), Editable);
}

bool FQuestGraphEditing::CanEdit() const
{
	const UEdGraph* Graph = View->GetCurrentGraph();
	return Graph && Graph->bEditable && View->GetGraphPanel()->IsGraphEditable();
}

FGraphPanelSelectionSet FQuestGraphEditing::Eligible(EOperation Operation) const
{
	FGraphPanelSelectionSet Result;
	for (UObject* Object : View->GetSelectedNodes())
	{
		UEdGraphNode* Node = Cast<UEdGraphNode>(Object);
		if (!Node || Node->GetGraph() != View->GetCurrentGraph()) continue;
		if (Operation != EOperation::Delete && !Node->CanDuplicateNode()) continue;
		if (Operation != EOperation::Copy && !Node->CanUserDeleteNode()) continue;
		Result.Add(Node);
	}
	return Result;
}

bool FQuestGraphEditing::CanUseSelection(EOperation Operation) const
{
	return (Operation == EOperation::Copy || CanEdit()) && !Eligible(Operation).IsEmpty();
}

FString FQuestGraphEditing::CopySelection(const FGraphPanelSelectionSet& Nodes)
{
	for (UObject* Object : Nodes) CastChecked<UEdGraphNode>(Object)->PrepareForCopying();
	FString Text;
	FEdGraphUtilities::ExportNodesToText(Nodes, Text);
	if (!Text.IsEmpty()) FPlatformApplicationMisc::ClipboardCopy(*Text);
	return Text;
}

void FQuestGraphEditing::CopyOrRemove(EOperation Operation)
{
	if (Operation != EOperation::Copy && !CanEdit()) return;
	const auto Nodes = Eligible(Operation);
	if (Nodes.IsEmpty()) return;
	if (Operation != EOperation::Delete)
	{
		const FString Text = CopySelection(Nodes);
		if (Operation == EOperation::Copy || Text.IsEmpty()) return;

		// ClipboardCopy has no return value. Keep the selected nodes if their data could not be copied.
		FString CopiedText;
		FPlatformApplicationMisc::ClipboardPaste(CopiedText);
		if (CopiedText != Text) return;
	}
	const auto& G = FGenericCommands::Get();
	const FScopedTransaction Transaction((Operation == EOperation::Cut ? G.Cut : G.Delete)->GetDescription());
	UEdGraph* Graph = View->GetCurrentGraph();
	Graph->Modify();
	for (UObject* Object : Nodes)
	{
		auto* Node = CastChecked<UEdGraphNode>(Object);
		View->SetNodeSelection(Node, false);
		Node->Modify();
		Graph->RemoveNode(Node);
	}
}

bool FQuestGraphEditing::CanPaste() const
{
	if (!CanEdit()) return false;
	FString Text;
	FPlatformApplicationMisc::ClipboardPaste(Text);
	return FEdGraphUtilities::CanImportNodesFromText(View->GetCurrentGraph(), Text);
}

void FQuestGraphEditing::Paste()
{
	if (!CanEdit()) return;
	FString Text;
	FPlatformApplicationMisc::ClipboardPaste(Text);
	PasteNodesFromText(Text, FGenericCommands::Get().Paste->GetDescription());
}

void FQuestGraphEditing::PasteNodesFromText(const FString& Text, const FText& TransactionDescription)
{
	UEdGraph* Graph = View->GetCurrentGraph();
	if (!FEdGraphUtilities::CanImportNodesFromText(Graph, Text)) return;
	const FScopedTransaction Transaction(TransactionDescription);
	Graph->Modify();
	TSet<UEdGraphNode*> Pasted;
	FEdGraphUtilities::ImportNodesFromText(Graph, Text, Pasted);
	if (Pasted.IsEmpty()) return;
	TMap<FGuid, FGuid> Identities;
	TArray<UQuestlineNode_Entry*> Entries;
	for (UEdGraphNode* Node : Pasted) CollectCopiedIdentities(Node, false, Identities, Entries);
	for (auto* Entry : Entries) Entry->RemapLocalIncomingSources(Identities);
	View->ClearSelectionSet();
	FVector2f Center = FVector2f::ZeroVector;
	for (const auto* Node : Pasted) Center += FVector2f(Node->NodePosX, Node->NodePosY);
	const FVector2f Offset = View->GetPasteLocation2f() - Center / Pasted.Num();
	for (auto* Node : Pasted)
	{
		Node->NodePosX = FMath::RoundToInt(Node->NodePosX + Offset.X);
		Node->NodePosY = FMath::RoundToInt(Node->NodePosY + Offset.Y);
		Node->SnapToGrid(SNodePanel::GetSnapGridSize());
		Node->CreateNewGuid();
		View->SetNodeSelection(Node, true);
	}
	Graph->NotifyGraphChanged();
}

void FQuestGraphEditing::Duplicate()
{
	if (!CanEdit()) return;
	const auto Nodes = Eligible(EOperation::Copy);
	if (Nodes.IsEmpty()) return;
	PasteNodesFromText(CopySelection(Nodes), FGenericCommands::Get().Duplicate->GetDescription());
}

bool FQuestGraphEditing::CanRename() const
{
	const auto& Selected = View->GetSelectedNodes();
	const auto* Node = Selected.Num() == 1 ? Cast<UEdGraphNode>(*Selected.CreateConstIterator()) : nullptr;
	return CanEdit() && Node && Node->GetCanRenameNode();
}

void FQuestGraphEditing::Rename()
{
	if (!CanRename()) return;
	auto* Node = CastChecked<UEdGraphNode>(*View->GetSelectedNodes().CreateConstIterator());
	const SGraphPanel* Panel = View->GetGraphPanel();
	const TSharedPtr<SGraphNode> NodeWidget = Panel ? Panel->GetNodeWidgetFromGuid(Node->NodeGuid) : nullptr;
	FSlateRect NodeRect;
	if (!NodeWidget.IsValid() || !View->GetBoundsForNode(Node, NodeRect, /*Padding*/ 0.f))
	{
		UE_LOG(LogSimpleQuest, Verbose, TEXT("Rename: '%s' has no widget in the graph on screen; its title was not opened."), *Node->GetName());
		return;
	}

	// A node wholly on screen opens its title where it is. Any other gets a jump: the view centers on the node, at 1:1 zoom, and
	// the title opens once the node is in view. The engine's own call for this (IsNodeTitleVisible with a rename, which the
	// Blueprint editor's F2 also uses) can't serve: its on-screen test passes a node with little more than its top-left corner
	// in view, and its scroll cancels itself.
	const FVector2f ViewMin = Panel->PanelCoordToGraphCoord(FVector2f::ZeroVector);
	const FVector2f PanelSize = Panel->GetTickSpaceGeometry().GetLocalSize();
	const FVector2f ViewMax = Panel->PanelCoordToGraphCoord(PanelSize);
	const FSlateRect ViewRect(ViewMin.X, ViewMin.Y, ViewMax.X, ViewMax.Y);
	const bool bWhollyOnScreen = FSlateRect::IsRectangleContained(ViewRect, NodeRect);
	UE_LOG(LogSimpleQuest, Verbose, TEXT("Rename: '%s' spans (%.0f, %.0f)-(%.0f, %.0f), the view (%.0f, %.0f)-(%.0f, %.0f): %s."),
		*Node->GetName(), NodeRect.Left, NodeRect.Top, NodeRect.Right, NodeRect.Bottom, ViewRect.Left, ViewRect.Top, ViewRect.Right,
		ViewRect.Bottom, bWhollyOnScreen ? TEXT("opening its title where it is") : TEXT("centering the view on it to open its title"));

	if (bWhollyOnScreen)
	{
		// The graph panel opens a pending rename on a selected node in view, and this node is both
		NodeWidget->RequestRename();
	}
	else
	{
		View->JumpToNode(Node, /*bRequestRename*/ true, /*bSelectNode*/ true);
	}
}

void FQuestGraphEditing::CreateComment()
{
	UEdGraph* Graph = View->GetCurrentGraph();
	if (CanEdit() && Graph)
		if (const auto Action = Graph->GetSchema()->GetCreateCommentAction())
			Action->PerformAction(Graph, nullptr, View->GetPasteLocation2f());
}

#undef LOCTEXT_NAMESPACE

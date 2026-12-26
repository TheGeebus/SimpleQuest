// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Toolkit/QuestlineGraphPanel.h"
#include "Toolkit/QuestGraphEditing.h"
#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphSchema.h"
#include "GraphEditorActions.h"
#include "Nodes/QuestlineNode_Quest.h"
#include "Nodes/QuestlineNode_Knot.h"
#include "Nodes/QuestlineNode_Exit.h"
#include "Nodes/QuestlineNode_Step.h"
#include "Nodes/QuestlineNode_LinkedQuestline.h"
#include "Nodes/Prerequisites/QuestlineNode_PrerequisiteAnd.h"
#include "Nodes/Prerequisites/QuestlineNode_PrerequisiteOr.h"
#include "Nodes/Prerequisites/QuestlineNode_PrerequisiteNot.h"
#include "SGraphPanel.h"
#include "SimpleQuestEditor.h"
#include "Debug/QuestNodeDebugState.h"
#include "Debug/QuestPIEDebugChannel.h"
#include "Quests/Types/QuestActivationBlocker.h"
#include "Styling/SlateStyleRegistry.h"
#include "Framework/Application/SlateApplication.h"
#include "Settings/SimpleQuestEditorVisualSettings.h"
#include "SGraphNode.h"
#include "SimpleQuestLog.h"


namespace PIEOverlay_Style
{
    // sRGB-correct per-state tints. FColor → FLinearColor constructor does sRGB→linear conversion so authored values match
    // their on-screen appearance. Priority order matches FQuestPIEDebugChannel::QueryNodeState's selection logic.
    static const FLinearColor PendingGiver = FLinearColor(FColor( 80, 180, 230));  // cyan — waiting
    static const FLinearColor Live         = FLinearColor(FColor(250, 200,  60));  // amber — running
    static const FLinearColor Completed    = FLinearColor(FColor( 90, 210, 110));  // green — done
    static const FLinearColor Deactivated  = FLinearColor(FColor(150, 150, 150));  // grey — inert
    static const FLinearColor DebugBadge   = FLinearColor(FColor(250, 200,  60));  // badge text color when overlay active

    // Gating ring, drawn outside the lifecycle halo. Blocked is an explicit lockout and outranks an unmet prerequisite,
    // which is deliberately the prerequisite wire's own hue so a gated node and the wire gating it read as one idea.
    static const FLinearColor GateBlocked  = FLinearColor(FColor(230,  60,  60));  // red — externally locked out
    static const FLinearColor GatePrereq   = FLinearColor(0.603212f, 0.128689f, 0.651406f);
    static const FLinearColor RefusalPulse = FLinearColor::Red /* FLinearColor(FColor(255, 70, 70)) */ ;   // refused activation — fades out

    const FLinearColor& ColorForState(EQuestNodeDebugState State)
    {
        switch (State)
        {
        case EQuestNodeDebugState::PendingGiver:  return PendingGiver;
        case EQuestNodeDebugState::Live:          return Live;
        case EQuestNodeDebugState::Completed:     return Completed;
        case EQuestNodeDebugState::Deactivated:   return Deactivated;
        default:                                  return Deactivated; // unused — Unknown returns early before this is called
        }
    }
}

void SQuestlineGraphPanel::Construct(const FArguments& InArgs, UEdGraph* InGraph, const TSharedPtr<FUICommandList>& InCommands)
{
    FSlateApplication::Get().OnFocusChanging().AddSP(this, &SQuestlineGraphPanel::HandleFocusChanging);
    FSlateApplication::Get().OnApplicationActivationStateChanged().AddSP(this, &SQuestlineGraphPanel::HandleApplicationActivationChanged);
    ViewCommands = MakeShared<FUICommandList>();
    if (InCommands) ViewCommands->Append(InCommands.ToSharedRef());
    auto Events = InArgs._GraphEvents;
    AuthorShortcut = Events.OnSpawnNodeByShortcutAtLocation;
    Events.OnSpawnNodeByShortcutAtLocation.BindSP(this, &SQuestlineGraphPanel::SpawnByShortcut);
    const auto Editable = [Graph = MakeWeakObjectPtr(InGraph)]
    {
        return Graph.IsValid() && Graph->bEditable;
    };
    SAssignNew(GraphEditor, SGraphEditor)
        .IsEditable_Lambda(Editable)
        .GraphToEdit(InGraph)
        .AssetEditorToolkit(InArgs._AssetEditorToolkit)
        .OnNavigateHistoryBack(InArgs._OnNavigateHistoryBack)
        .OnNavigateHistoryForward(InArgs._OnNavigateHistoryForward)
        .AdditionalCommands(ViewCommands)
        .GraphEvents(Events);
    Editing = MakeShared<FQuestGraphEditing>(GraphEditor.ToSharedRef(), Events.OnNodeDoubleClicked);
    Editing->Bind(ViewCommands.ToSharedRef());
    ChildSlot[GraphEditor.ToSharedRef()];
}

void SQuestlineGraphPanel::Tick(const FGeometry& AllottedGeometry, const double InCurrentTime, const float InDeltaTime)
{
    SCompoundWidget::Tick(AllottedGeometry, InCurrentTime, InDeltaTime);
    if (PendingJumpNode.IsValid() && bHasTicked)
    {
        GraphEditor->JumpToNode(PendingJumpNode.Get(), false, true);
        PendingJumpNode = nullptr;
    }
    bHasTicked = true;
    if (!PendingAlignments.IsEmpty()) ProcessPendingAlignments();
    if (PendingRename.bKeyReleased) ProcessPendingRename();

    // Poll paint invalidation while the PIE debug channel is active so the overlay stays live as WorldState facts change
    // mid-game. Low cost — Invalidate(Paint) coalesces with Slate's per-frame paint pass; OnPaint's debug-overlay block
    // only does real work when IsActive() is true, so the cost outside PIE is zero.
    if (FQuestPIEDebugChannel* Channel = FSimpleQuestEditor::GetPIEDebugChannel())
    {
        if (Channel->IsActive())
        {
            Invalidate(EInvalidateWidget::Paint);
        }
    }
}


/*-------------------------------------------*
 *          Helpers
 *-------------------------------------------*/

namespace
{
    // A single mapping for the public key query and native graph placement.
    UClass* PlacementClass(FKey Key, bool bModified)
    {
        if (bModified) return nullptr;
        if (Key == EKeys::Q) return UQuestlineNode_Quest::StaticClass();
        if (Key == EKeys::W) return UQuestlineNode_Step::StaticClass();
        if (Key == EKeys::E) return UQuestlineNode_LinkedQuestline::StaticClass();
        if (Key == EKeys::R) return UQuestlineNode_Knot::StaticClass();
        if (Key == EKeys::X) return UQuestlineNode_Exit::StaticClass();
        if (Key == EKeys::A) return UQuestlineNode_PrerequisiteAnd::StaticClass();
        if (Key == EKeys::S) return UQuestlineNode_PrerequisiteOr::StaticClass();
        if (Key == EKeys::D) return UQuestlineNode_PrerequisiteNot::StaticClass();
        return nullptr;
    }
}

bool SQuestlineGraphPanel::IsPlacementHotkey(const FKeyEvent& KeyEvent)
{
    return PlacementClass(KeyEvent.GetKey(), KeyEvent.GetModifierKeys().AnyModifiersDown()) != nullptr;
}

void SQuestlineGraphPanel::ProcessPendingAlignments()
{
    SGraphPanel* Panel = GraphEditor.IsValid() ? GraphEditor->GetGraphPanel() : nullptr;
    if (!Panel || !Panel->IsGraphEditable())
    {
        PendingAlignments.Reset();
        return;
    }

    // The pin widget becomes measurable after layout. Use its actual icon,
    // including at non-default zoom, and discard requests invalidated by Undo.
    for (int32 Index = PendingAlignments.Num() - 1; Index >= 0; --Index)
    {
        auto& Entry = PendingAlignments[Index];
        TSharedPtr<SGraphPin> Widget = Entry.Pin.FindInGraphPanel(*Panel);
        TSharedPtr<SWidget> Icon = Widget ? Widget->GetPinImageWidget() : nullptr;
        if (!Icon || Icon->GetTickSpaceGeometry().GetLocalSize().IsNearlyZero())
        {
            if (++Entry.Attempts >= 5) PendingAlignments.RemoveAt(Index);
            continue;
        }

        UEdGraphPin* Pin = Widget->GetPinObj();
        UEdGraphNode* Node = Pin ? Pin->GetOwningNode() : nullptr;
        if (Node && Node->GetGraph() == GraphEditor->GetCurrentGraph() && Node->GetGraph()->Nodes.Contains(Node))
        {
            const FGeometry& Geometry = Icon->GetTickSpaceGeometry();
            const FVector2f Center = Geometry.LocalToAbsolute(Geometry.GetLocalSize() * 0.5f);
            const FVector2f Delta = Entry.Target - Panel->PanelCoordToGraphCoord(Panel->GetTickSpaceGeometry().AbsoluteToLocal(Center));
            Node->Modify();
            Node->NodePosX += FMath::RoundToInt(Delta.X);
            Node->NodePosY += FMath::RoundToInt(Delta.Y);
            Node->GetGraph()->NotifyGraphChanged();
        }
        PendingAlignments.RemoveAt(Index);
    }
}

FReply SQuestlineGraphPanel::SpawnByShortcut(FInputChord Chord, const FVector2f& Position)
{
    if (AuthorShortcut.IsBound())
    {
        const FReply Reply = AuthorShortcut.Execute(Chord, Position);
        if (Reply.IsEventHandled()) return Reply;
    }
    // Modifiers may have changed between key down and the mouse click.
    const auto& Slate = FSlateApplication::Get();
    UClass* Type = PlacementClass(Chord.Key, Chord.HasAnyModifierKeys() || Slate.GetModifierKeys().AnyModifiersDown());
    if (!Type || !GraphEditor->GetGraphPanel()->IsGraphEditable()) return FReply::Unhandled();

    // SGraphPanel owns drag cancellation, auto-wiring and positioning on a wire.
    const bool bOnWire = Slate.IsDragDropping();
    UEdGraph* Graph = GraphEditor->GetCurrentGraph();
    auto* Template = NewObject<UEdGraphNode>(GetTransientPackage(), Type);
    const FVector2f PinOffset(8.f, Chord.Key == EKeys::R ? 8.f : 36.f);
    UEdGraphNode* Node = FEdGraphSchemaAction_NewNode::SpawnNodeFromTemplate(Graph, Template, Position - PinOffset, true);
    PendingRename = {};
    if (!Node) return FReply::Unhandled();
    if (!bOnWire && !Node->IsA<UQuestlineNode_Knot>())
    {
        for (UEdGraphPin* Pin : Node->Pins)
        {
            if (Pin && Pin->Direction == EGPD_Input && !Pin->bHidden)
            {
                PendingAlignments.Add(FPendingPinAlignment{FGraphPinHandle(Pin), Position});
                break;
            }
        }
    }
    if (Node->GetCanRenameNode())
    {
        PendingRename.Node = Node;
        PendingRename.Key = Chord.Key;
    }
    return FReply::Handled();
}

FReply SQuestlineGraphPanel::OnPreviewKeyDown(const FGeometry& Geometry, const FKeyEvent& Event)
{
    if (GraphEditor.IsValid() && !GraphEditor->GetGraphPanel()->IsGraphEditable())
    {
        // SGraphEditor binds this native command without a read-only check.
        const FInputChord Pressed(Event.GetKey(), Event.IsShiftDown(), Event.IsControlDown(), Event.IsAltDown(), Event.IsCommandDown());
        const auto& Command = FGraphEditorCommands::Get().StraightenConnections;
        if (Pressed == *Command->GetActiveChord(EMultipleKeyBindingIndex::Primary)
            || Pressed == *Command->GetActiveChord(EMultipleKeyBindingIndex::Secondary))
        {
            return FReply::Handled();
        }
    }
    return SCompoundWidget::OnPreviewKeyDown(Geometry, Event);
}

FReply SQuestlineGraphPanel::OnKeyUp(const FGeometry& Geometry, const FKeyEvent& KeyEvent)
{
    if (PendingRename.Node.IsValid() && KeyEvent.GetKey() == PendingRename.Key) PendingRename.bKeyReleased = true;
    return SCompoundWidget::OnKeyUp(Geometry, KeyEvent);
}

void SQuestlineGraphPanel::HandleFocusChanging(const FFocusEvent& FocusEvent, const FWeakWidgetPath& OldFocusedWidgetPath,
    const TSharedPtr<SWidget>& OldFocusedWidget, const FWidgetPath& NewFocusedWidgetPath, const TSharedPtr<SWidget>& NewFocusedWidget)
{
    if (!NewFocusedWidgetPath.ContainsWidget(this)) PendingRename = {};
}

void SQuestlineGraphPanel::HandleApplicationActivationChanged(bool bIsActive)
{
    if (!bIsActive) PendingRename = {};
}

void SQuestlineGraphPanel::ProcessPendingRename()
{
    UEdGraphNode* Node = PendingRename.Node.Get();
    SGraphPanel* Panel = GraphEditor.IsValid() ? GraphEditor->GetGraphPanel() : nullptr;
    if (!Node || !Panel || !Panel->IsGraphEditable() || Node->GetGraph() != GraphEditor->GetCurrentGraph()
        || !Node->GetGraph() || !Node->GetGraph()->Nodes.Contains(Node) || !Node->GetCanRenameNode())
    {
        // The placement was undone or the node deleted before the key came up, or the editor is closing
        PendingRename = FPendingHotkeyRename();
        return;
    }

    // The node's widget appears a frame or two after the node does, so a key released that quickly waits for it here. Past the
    // cap, the graph on screen is most likely no longer the one the node was placed in.
    static constexpr int32 MaxAttempts = 5;
    const TSharedPtr<SGraphNode> NodeWidget = Panel->GetNodeWidgetFromGuid(Node->NodeGuid);
    if (!NodeWidget.IsValid())
    {
        if (++PendingRename.Attempts < MaxAttempts) return;
        UE_LOG(LogSimpleQuest, Verbose, TEXT("Hotkey rename: '%s' has no widget on screen; its title was not opened."), *Node->GetName());
        PendingRename = FPendingHotkeyRename();
        return;
    }

    // The graph panel opens a pending rename only on a selected node, so select it alone, as the context menu leaves a new node
    GraphEditor->ClearSelectionSet();
    GraphEditor->SetNodeSelection(Node, true);
    NodeWidget->RequestRename();
    UE_LOG(LogSimpleQuest, Verbose, TEXT("Hotkey rename: opened the title of '%s' for renaming."), *Node->GetName());
    PendingRename = FPendingHotkeyRename();
}

void SQuestlineGraphPanel::JumpToNodeWhenReady(UEdGraphNode* Node)
{
    if (!Node || !GraphEditor.IsValid()) return;
    if (bHasTicked)
        GraphEditor->JumpToNode(Node, false, true);
    else
        PendingJumpNode = Node;
}

/*-------------------------------------------*
 * Examiner Hover Behaviors
 *-------------------------------------------*/

void SQuestlineGraphPanel::SetHoverHighlightedNodes(const TArray<UEdGraphNode*>& Nodes)
{
	TSet<TWeakObjectPtr<UEdGraphNode>> NewSet;
	for (UEdGraphNode* Node : Nodes)
	{
		if (Node) NewSet.Add(Node);
	}
	if (NewSet.Num() != HoverHighlightedNodes.Num() || !NewSet.Includes(HoverHighlightedNodes))
	{
		HoverHighlightedNodes = MoveTemp(NewSet);
		Invalidate(EInvalidateWidget::Paint);
	}
}

void SQuestlineGraphPanel::ClearHoverHighlight()
{
	if (HoverHighlightedNodes.Num() > 0)
	{
		HoverHighlightedNodes.Empty();
		Invalidate(EInvalidateWidget::Paint);
	}
}

int32 SQuestlineGraphPanel::OnPaint(const FPaintArgs& Args, const FGeometry& AllottedGeometry, const FSlateRect& MyCullingRect, FSlateWindowElementList& OutDrawElements, int32 LayerId, const FWidgetStyle& InWidgetStyle, bool bParentEnabled) const
{
    // Paint children first so each node widget's cached paint geometry is fresh when we query it below.
    const int32 ChildLayer = SCompoundWidget::OnPaint(Args, AllottedGeometry, MyCullingRect, OutDrawElements, LayerId, InWidgetStyle, bParentEnabled);

    if (!GraphEditor.IsValid())
    {
        return ChildLayer;
    }

    SGraphPanel* Panel = GraphEditor->GetGraphPanel();
    if (!Panel)
    {
        return ChildLayer;
    }

    const FLinearColor HighlightColor = SQ_ED_HOVER_HIGHLIGHT;
    // Twice the selected-shadow inflation so the hover halo reads louder than a plain selection.
    const FVector2f ShadowInflate = UE::Slate::CastToVector2f(GetDefault<UGraphEditorSettings>()->GetShadowDeltaSize()) * 2.f;

    // Graph-space viewport rect — derived from the panel's view offset, size, and zoom. Used to cull halos for nodes
    // that are currently off-screen in graph coordinates, independent of their (possibly stale) paint-space geometry.
    // SGraphPanel applies zoom as a render transform, so SGraphNode::GetDesiredSize() is 1:1 with graph units.
    const float Zoom = FMath::Max(Panel->GetZoomAmount(), KINDA_SMALL_NUMBER);
    const FVector2D ViewOffset = Panel->GetViewOffset();
    const FVector2D PanelLocalSize = Panel->GetTickSpaceGeometry().GetLocalSize();
    const FSlateRect ViewGraphRect(
        ViewOffset.X,
        ViewOffset.Y,
        ViewOffset.X + PanelLocalSize.X / Zoom,
        ViewOffset.Y + PanelLocalSize.Y / Zoom);

    // One brush for every band. The hover, the lifecycle halo, and the gating ring are the same glow at different
    // inflations, which is what lets them read as concentric rings of one system rather than three decorations.
    static const ISlateStyle* SimpleQuestStyle = FSlateStyleRegistry::FindSlateStyle("SimpleQuestStyle");
    const FSlateBrush* HaloBrush = SimpleQuestStyle
        ? SimpleQuestStyle->GetBrush("SimpleQuest.Graph.Node.HoverHalo")
        : FAppStyle::GetBrush("Graph.Node.ShadowSelected");  // fallback if style missing

    // ---- PIE debug overlay pass ------------------------------------------------------------------------------------
    // Runs only when PIE is active and the channel has resolved subsystems. Paints a state-colored halo per content
    // node at S and a gating ring outside it at 1.6S. Drawn BEFORE the hover pass so the hover can size itself to sit
    // outside whatever bands a node ends up wearing.
    FQuestPIEDebugChannel* DebugChannel = FSimpleQuestEditor::GetPIEDebugChannel();
    const bool bDebugActive = DebugChannel && DebugChannel->IsActive();

    int32 TopLayer = ChildLayer;
    if (bDebugActive)
    {
        const int32 DebugOverlayLayer = ChildLayer + 1;

        for (UEdGraphNode* Node : Panel->GetGraphObj()->Nodes)
        {
            if (!Node) continue;

            const EQuestNodeDebugState State = DebugChannel->QueryNodeState(Node);
            const TArray<FQuestActivationBlocker> Gating = DebugChannel->QueryNodeGating(Node);
            if (State == EQuestNodeDebugState::Unknown && Gating.Num() == 0) continue;

            TSharedPtr<SGraphNode> NodeWidget = Panel->GetNodeWidgetFromGuid(Node->NodeGuid);
            if (!NodeWidget.IsValid()) continue;

            const FVector2D NodeGraphPos(Node->NodePosX, Node->NodePosY);
            const FVector2D NodeGraphSize = NodeWidget->GetDesiredSize();
            const FSlateRect NodeGraphRect(NodeGraphPos.X, NodeGraphPos.Y, NodeGraphPos.X + NodeGraphSize.X, NodeGraphPos.Y + NodeGraphSize.Y);
            if (!FSlateRect::DoRectanglesIntersect(NodeGraphRect, ViewGraphRect)) continue;

            const FGeometry& NodeGeom = NodeWidget->GetPaintSpaceGeometry();
            if (NodeGeom.GetLocalSize().IsNearlyZero()) continue;

            // A refusal is the ABSENCE of a state change, so it pulses the lifecycle halo - the layer that should have
            // advanced and didn't. On a node holding no state at all, the halo appears in the pulse color and fades to
            // nothing, which is what the attempted transition did.
            const float RefusalAlpha = DebugChannel->GetRefusalPulseAlpha(Node);
            const bool bHasState = State != EQuestNodeDebugState::Unknown;
            if (bHasState || RefusalAlpha > 0.f)
            {
                FLinearColor HaloColor = bHasState ? PIEOverlay_Style::ColorForState(State) : PIEOverlay_Style::RefusalPulse;
                if (bHasState && RefusalAlpha > 0.f) HaloColor = FMath::Lerp(HaloColor, PIEOverlay_Style::RefusalPulse, RefusalAlpha);
                if (!bHasState) HaloColor.A = RefusalAlpha;

                FSlateDrawElement::MakeBox(
                    OutDrawElements,
                    DebugOverlayLayer,
                    NodeGeom.ToInflatedPaintGeometry(ShadowInflate),
                    HaloBrush,
                    ESlateDrawEffect::None,
                    HaloColor
                );
            }

            // Gating reads as a ring outside the lifecycle halo rather than replacing its color, because the two are
            // independent: a node can be live and gated at once, and collapsing them hides whichever loses.
            if (Gating.Num() > 0)
            {
                const bool bBlocked = Gating.ContainsByPredicate([](const FQuestActivationBlocker& B)
                    { return B.Reason == EQuestActivationBlocker::Blocked; });
                FSlateDrawElement::MakeBox(
                    OutDrawElements,
                    DebugOverlayLayer - 1,
                    NodeGeom.ToInflatedPaintGeometry(ShadowInflate * 1.6f),
                    HaloBrush,
                    ESlateDrawEffect::None,
                    bBlocked ? PIEOverlay_Style::GateBlocked : PIEOverlay_Style::GatePrereq
                );
            }
        }
        TopLayer = DebugOverlayLayer;

        // ---- "DEBUG (PIE)" badge in the panel's top-left corner -------------------------------------------------------
        const FSlateFontInfo BadgeFont = FCoreStyle::GetDefaultFontStyle("Bold", 10);
        const FVector2D BadgePos(12.f, 8.f);
        FSlateDrawElement::MakeText(
            OutDrawElements,
            DebugOverlayLayer + 1,
            AllottedGeometry.ToOffsetPaintGeometry(BadgePos),
            FString(TEXT("DEBUG (PIE)")),
            BadgeFont,
            ESlateDrawEffect::None,
            PIEOverlay_Style::DebugBadge
        );
        TopLayer = DebugOverlayLayer + 1;
    }

    // ---- Hover highlight, drawn last and outermost ----------------------------------------------------------------
    // The hover band sits OUTSIDE whatever debug bands this node is wearing: the lifecycle halo (or its refusal pulse)
    // at S, the gating ring at 1.6S. Same brush and same node as those, so sharing a band would mean the two colors
    // fighting through the glow; stepping out by the ring's own 0.6S keeps the bands evenly spaced. Outside PIE the
    // node wears nothing and the band hugs it as before. Topmost layer, so any soft-edge overlap resolves to hover.
    const int32 HoverLayer = TopLayer + 1;
    for (const TWeakObjectPtr<UEdGraphNode>& WeakNode : HoverHighlightedNodes)
    {
        UEdGraphNode* Node = WeakNode.Get();
        if (!Node) continue;

        TSharedPtr<SGraphNode> NodeWidget = Panel->GetNodeWidgetFromGuid(Node->NodeGuid);
        if (!NodeWidget.IsValid()) continue;

        // Cull in graph space — skip nodes outside the current viewport. Paint-space geometry goes stale for culled
        // nodes (SGraphPanel stops painting them, so their cached geometry stays at the last visible position near an
        // edge). Testing the authoritative NodePosX/Y against ViewGraphRect avoids relying on the stale cache.
        const FVector2D NodeGraphPos(Node->NodePosX, Node->NodePosY);
        const FVector2D NodeGraphSize = NodeWidget->GetDesiredSize();
        const FSlateRect NodeGraphRect(
            NodeGraphPos.X,
            NodeGraphPos.Y,
            NodeGraphPos.X + NodeGraphSize.X,
            NodeGraphPos.Y + NodeGraphSize.Y);
        if (!FSlateRect::DoRectanglesIntersect(NodeGraphRect, ViewGraphRect)) continue;

        // For on-screen nodes, paint-space is fresh (children were just painted by the SCompoundWidget::OnPaint call
        // at the top of this method) — use it to position the halo exactly where the node was drawn.
        const FGeometry& NodeGeom = NodeWidget->GetPaintSpaceGeometry();
        if (NodeGeom.GetLocalSize().IsNearlyZero()) continue;

        float BandScale = 1.f;
        if (bDebugActive)
        {
            const bool bInnerBand = DebugChannel->QueryNodeState(Node) != EQuestNodeDebugState::Unknown
                                 || DebugChannel->GetRefusalPulseAlpha(Node) > 0.f;
            const bool bRing = DebugChannel->QueryNodeGating(Node).Num() > 0;
            BandScale = bRing ? 2.2f : (bInnerBand ? 1.6f : 1.f);
        }

        FSlateDrawElement::MakeBox(
            OutDrawElements,
            HoverLayer,
            NodeGeom.ToInflatedPaintGeometry(ShadowInflate * BandScale),
            HaloBrush,
            ESlateDrawEffect::None,
            HighlightColor
        );
    }
    TopLayer = HoverLayer;

    return TopLayer;
}


// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Toolkit/QuestlineGraphPanel.h"
#include "Graph/QuestlineGraphSchema.h"
#include "Nodes/QuestlineNode_Quest.h"
#include "Nodes/QuestlineNode_Knot.h"
#include "Nodes/QuestlineNode_Exit.h"
#include "Nodes/QuestlineNode_Step.h"
#include "Nodes/QuestlineNode_LinkedQuestline.h"
#include "Nodes/Prerequisites/QuestlineNode_PrerequisiteAnd.h"
#include "Nodes/Prerequisites/QuestlineNode_PrerequisiteNot.h"
#include "Nodes/Prerequisites/QuestlineNode_PrerequisiteOr.h"
#include "EdGraph/EdGraph.h"
#include "ScopedTransaction.h"
#include "Framework/Application/SlateApplication.h"
#include "GraphEditorDragDropAction.h"
#include "SGraphPanel.h"
#include "SimpleQuestEditor.h"
#include "SimpleQuestLog.h"
#include "Debug/QuestNodeDebugState.h"
#include "Debug/QuestPIEDebugChannel.h"
#include "Quests/Types/QuestActivationBlocker.h"
#include "Styling/SlateStyleRegistry.h"
#include "Settings/SimpleQuestEditorVisualSettings.h"


namespace PIEOverlay_Style
{
    // sRGB-correct per-state tints. FColor → FLinearColor constructor does sRGB→linear conversion so authored values match
    // their on-screen appearance. Priority order matches FQuestPIEDebugChannel::QueryNodeState's selection logic.
    static const FLinearColor PendingGiver = FLinearColor(FColor( 80, 180, 230));  // cyan - waiting
    static const FLinearColor Live         = FLinearColor(FColor(250, 200,  60));  // amber - running
    static const FLinearColor Completed    = FLinearColor(FColor( 90, 210, 110));  // green - done
    static const FLinearColor Deactivated  = FLinearColor(FColor(150, 150, 150));  // grey - inert
    static const FLinearColor DebugBadge   = FLinearColor(FColor(250, 200,  60));  // badge text color when overlay active

    // Gating ring, drawn outside the lifecycle halo. Blocked is an explicit lockout and outranks an unmet prerequisite,
    // which is deliberately the prerequisite wire's own hue so a gated node and the wire gating it read as one idea.
    static const FLinearColor GateBlocked  = FLinearColor(FColor(230,  60,  60));  // red - externally locked out
    static const FLinearColor GatePrereq   = FLinearColor(0.603212f, 0.128689f, 0.651406f);
    static const FLinearColor RefusalPulse = FLinearColor::Red /* FLinearColor(FColor(255, 70, 70)) */ ;   // refused activation - fades out

    const FLinearColor& ColorForState(EQuestNodeDebugState State)
    {
        switch (State)
        {
        case EQuestNodeDebugState::PendingGiver:  return PendingGiver;
        case EQuestNodeDebugState::Live:          return Live;
        case EQuestNodeDebugState::Completed:     return Completed;
        case EQuestNodeDebugState::Deactivated:   return Deactivated;
        default:                                  return Deactivated; // unused - Unknown returns early before this is called
        }
    }
}

void SQuestlineGraphPanel::Construct(const FArguments& InArgs, UEdGraph* InGraph, const TSharedPtr<FUICommandList>& InCommands)
{
    SAssignNew(GraphEditor, SGraphEditor)
        .IsEditable(true)
        .GraphToEdit(InGraph)
        .AdditionalCommands(InCommands)
        .GraphEvents(InArgs._GraphEvents);

    ChildSlot[ GraphEditor.ToSharedRef() ];
    FSlateApplication::Get().OnFocusChanging().AddSP(this, &SQuestlineGraphPanel::HandleFocusChanging);
    FSlateApplication::Get().OnApplicationActivationStateChanged().AddSP(this, &SQuestlineGraphPanel::HandleApplicationActivationChanged);

    // Subscribe to OnGraphChanged so the right-click action-menu drag-from-pin path also benefits from pin-precise
    // alignment, not just the QWERX hotkey path. Two-stage flow: this handler captures (Node, CursorPos) at AddNode
    // time; the next Tick resolves the autowired pin and hands off to the existing alignment queue. Handle stored so
    // we can unsubscribe in the destructor.
    if (InGraph)
    {
        SubscribedGraph = InGraph;
        GraphChangedDelegateHandle = InGraph->AddOnGraphChangedHandler(FOnGraphChanged::FDelegate::CreateSP(this, &SQuestlineGraphPanel::OnGraphAddedNodeNotify));
    }
}

SQuestlineGraphPanel::~SQuestlineGraphPanel()
{
    if (GraphChangedDelegateHandle.IsValid())
    {
        if (UEdGraph* Graph = SubscribedGraph.Get())
        {
            Graph->RemoveOnGraphChangedHandler(GraphChangedDelegateHandle);
        }
    }
}

void SQuestlineGraphPanel::Tick(const FGeometry& AllottedGeometry, const double InCurrentTime, const float InDeltaTime)
{
    SCompoundWidget::Tick(AllottedGeometry, InCurrentTime, InDeltaTime);
    if (PendingJumpNode && bHasTicked)
    {
        GraphEditor->JumpToNode(PendingJumpNode, false, true);
        PendingJumpNode = nullptr;
    }
    bHasTicked = true;

    // Two-stage drain. PendingConnectionLookups (action-menu path) resolves the autowired pin first, then enqueues
    // into PendingAlignments. PendingAlignments (both paths converge here) applies the position correction once
    // the node's Slate widget is realized. Order matters - process lookups first so any newly-resolved entries can
    // also drain into PendingAlignments in the same tick if widgets happen to be ready already.
    if (!PendingConnectionLookups.IsEmpty()) ProcessPendingConnectionLookups();
    if (!PendingAlignments.IsEmpty()) ProcessPendingAlignments();
    if (PendingRename.bKeyReleased) ProcessPendingRename();

    // Poll paint invalidation while the PIE debug channel is active so the overlay stays live as WorldState facts change
    // mid-game. Low cost - Invalidate(Paint) coalesces with Slate's per-frame paint pass; OnPaint's debug-overlay block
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

/**
 * Where a hotkey node first appears relative to the cursor, before its widget exists. Approximates Blueprint's "primary input
 * pin under the cursor" for a node with a title bar.
 *   - Regular nodes: title bar ~24 + half pin-row ~12 = 36 down, pin nub ~8 right
 *   - Knot node: small control point ~16x16, so centre it on the cursor
 *
 * Key+click and drag-from-pin both correct this once the widget exists (EnqueuePinAlignment / ProcessPendingAlignments), so the
 * pin lands exactly under the cursor whatever the node's shape. Only a key pressed mid-drag with no pin to align keeps this
 * estimate as the node's final position.
 */
static FVector2D GetPinAlignmentOffset(FKey Key)
{
    if (Key == EKeys::R) return FVector2D(-8.f, -8.f);
    return FVector2D(-8.f, -36.f);
}

/** The keys that place a node. SpawnNodeForKey maps each to its node class, so the two lists change together. */
static bool IsPlacementKey(FKey Key)
{
    return Key == EKeys::Q || Key == EKeys::W || Key == EKeys::E || Key == EKeys::R || Key == EKeys::X
        || Key == EKeys::A || Key == EKeys::S || Key == EKeys::D;
}

bool SQuestlineGraphPanel::IsPlacementHotkey(const FKeyEvent& KeyEvent)
{
    // AnyModifiersDown covers Shift, Ctrl, Alt, and Command; Caps Lock doesn't count
    return IsPlacementKey(KeyEvent.GetKey()) && !KeyEvent.GetModifierKeys().AnyModifiersDown();
}

/**
 * True while a text box has the keyboard, such as a node title being renamed. A letter pressed there is typing: the text box
 * stops the press from going any further, so it must not be noted as a held placement key either. Matched by widget type, as
 * the engine's Sequencer does (FPendingWidgetFocus::MakeNoTextEdit).
 */
static bool IsTypingIntoText()
{
    static const FName EditableTextType(TEXT("SEditableText"));
    static const FName MultiLineEditableTextType(TEXT("SMultiLineEditableText"));

    const TSharedPtr<SWidget> Focused = FSlateApplication::Get().GetKeyboardFocusedWidget();
    return Focused.IsValid() && (Focused->GetType() == EditableTextType || Focused->GetType() == MultiLineEditableTextType);
}

FVector2D SQuestlineGraphPanel::ToGraphCoords(const FGeometry& Geometry, FVector2D ScreenPos) const
{
    FVector2f ViewLocation;
    float ZoomAmount;
    GraphEditor->GetViewLocation(ViewLocation, ZoomAmount);
    const FVector2f LocalPos = Geometry.AbsoluteToLocal(ScreenPos);
    return FVector2D(ViewLocation + LocalPos / ZoomAmount);    
}

template<typename TNode>
UEdGraphNode* SQuestlineGraphPanel::SpawnNode(FVector2D GraphPos)
{
    UEdGraph* Graph = GraphEditor->GetCurrentGraph();
    FGraphNodeCreator<TNode> Creator(*Graph);
    UEdGraphNode* Node = Creator.CreateNode();
    Node->NodePosX = FMath::RoundToInt(GraphPos.X);
    Node->NodePosY = FMath::RoundToInt(GraphPos.Y);
    Creator.Finalize();
    return Node;
}

UEdGraphNode* SQuestlineGraphPanel::SpawnNodeForKey(FKey Key, FVector2D GraphPos)
{
    UEdGraph* Graph = GraphEditor->GetCurrentGraph();
    if (!Graph) return nullptr;

    Graph->Modify();
    UEdGraphNode* Node = nullptr;
    if      (Key == EKeys::Q) Node = SpawnNode<UQuestlineNode_Quest>(GraphPos);
    else if (Key == EKeys::W) Node = SpawnNode<UQuestlineNode_Step>(GraphPos);
    else if (Key == EKeys::E) Node = SpawnNode<UQuestlineNode_LinkedQuestline>(GraphPos);
    else if (Key == EKeys::R) Node = SpawnNode<UQuestlineNode_Knot>(GraphPos);
    else if (Key == EKeys::X) Node = SpawnNode<UQuestlineNode_Exit>(GraphPos);
    else if (Key == EKeys::A) Node = SpawnNode<UQuestlineNode_PrerequisiteAnd>(GraphPos);
    else if (Key == EKeys::S) Node = SpawnNode<UQuestlineNode_PrerequisiteOr>(GraphPos);
    else if (Key == EKeys::D) Node = SpawnNode<UQuestlineNode_PrerequisiteNot>(GraphPos);
    if (!Node) return nullptr;

    // Like a context-menu node, a hotkey node opens its title for renaming, but only once the key is released (see OnKeyUp).
    // A node with no title to rename (knot, Exit, AND, OR, NOT) clears any earlier request, so only the last node placed is
    // ever renamed.
    PendingRename = FPendingHotkeyRename();
    if (Node->GetCanRenameNode())
    {
        PendingRename.Node = Node;
        PendingRename.Key = Key;
    }
    return Node;
}

/*-------------------------------------------*
 *          Key Events
 *-------------------------------------------*/

FReply SQuestlineGraphPanel::OnPreviewKeyDown(const FGeometry& Geometry, const FKeyEvent& KeyEvent)
{
    // A modified key isn't a placement, even mid-drag. The editor runs no keyboard commands during a drag, so Ctrl+S here does nothing.
    if (!IsPlacementHotkey(KeyEvent)) return FReply::Unhandled();

    TSharedPtr<FDragDropOperation> DragOp = FSlateApplication::Get().GetDragDroppingContent();
    if (!DragOp.IsValid() || !DragOp->IsOfType<FGraphEditorDragDropAction>())
    {
        // Key+click path. The key is noted here, on its way down, because a placement key can also be a graph command that takes
        // the press before it would reach this panel again: Q is Straighten Connections. The press goes on unclaimed, so it does
        // both - the command runs now, and a click while the key is held places a node.
        if (IsTypingIntoText()) return FReply::Unhandled();
        if (!KeyEvent.IsRepeat())
        {
            UE_LOG(LogSimpleQuest, Verbose, TEXT("Hotkey: '%s' is held; a click on the graph places its node."), *KeyEvent.GetKey().ToString());
        }
        HeldHotkey = KeyEvent.GetKey();
        return FReply::Unhandled();
    }

    UEdGraphPin* FromPin = UQuestlineGraphSchema::GetActiveDragFromPin();
    UQuestlineGraphSchema::ClearActiveDragFromPin();

    FSlateApplication::Get().CancelDragDrop();

    // Cursor position in graph coords - this is where we want the connecting pin to land (drag-from-pin path) or
    // where the node's primary pin should land (no-FromPin fallback path, via the heuristic offset).
    const FVector2D CursorGraphPos = ToGraphCoords(Geometry, FSlateApplication::Get().GetCursorPos());
    const FVector2D SpawnGraphPos = FromPin
        ? CursorGraphPos                                          // pin-precise path: spawn at cursor; correct in Tick
        : CursorGraphPos + GetPinAlignmentOffset(KeyEvent.GetKey()); // fallback path: heuristic offset (no FromPin)

    const FScopedTransaction Transaction(NSLOCTEXT("SimpleQuestEditor", "HotkeyPlaceFromDrag", "Place Node (Hotkey)"));

    UEdGraphNode* NewNode = SpawnNodeForKey(KeyEvent.GetKey(), SpawnGraphPos);
    if (!NewNode) return FReply::Unhandled();

    UEdGraphPin* ConnectedPin = nullptr;
    if (FromPin)
    {
        // Snapshot the pin link state before AutowireNewNode so we can identify which pin received the connection.
        TSet<UEdGraphPin*> PreLinkedPins;
        for (UEdGraphPin* Pin : NewNode->Pins) { if (Pin) PreLinkedPins.Add(Pin); }

        NewNode->AutowireNewNode(FromPin);
        FromPin->GetOwningNode()->NodeConnectionListChanged();

        // Find the pin on NewNode that's now linked to FromPin - AutowireNewNode either connected one pin or none.
        for (UEdGraphPin* Pin : NewNode->Pins)
        {
            if (Pin && Pin->LinkedTo.Contains(FromPin))
            {
                ConnectedPin = Pin;
                break;
            }
        }
    }

    UEdGraph* Graph = NewNode->GetGraph();
    Graph->NotifyGraphChanged();
    if (UObject* Outer = Graph->GetOuter())
    {
        Outer->PostEditChange();
        Outer->MarkPackageDirty();
    }

    // Pin-precise alignment: enqueue a deferred correction so the connecting pin lands exactly at cursor once the
    // node's Slate widget is realized (next tick). Falls through silently for the no-FromPin path or any case where
    // AutowireNewNode didn't actually connect (Candidate walk found no acceptable target).
    if (FromPin && ConnectedPin)
    {
        EnqueuePinAlignment(NewNode, ConnectedPin, CursorGraphPos);
    }

    return FReply::Handled();
}

FReply SQuestlineGraphPanel::OnKeyUp(const FGeometry& Geometry, const FKeyEvent& KeyEvent)
{
    if (KeyEvent.GetKey() == HeldHotkey) HeldHotkey = EKeys::Invalid;

    // The key that placed a renamable node is up, so key repeat can no longer type into its title. Tick opens the title.
    if (PendingRename.Node.IsValid() && KeyEvent.GetKey() == PendingRename.Key) PendingRename.bKeyReleased = true;
    return FReply::Unhandled();
}

void SQuestlineGraphPanel::HandleFocusChanging(const FFocusEvent& FocusEvent, const FWeakWidgetPath& OldFocusedWidgetPath,
    const TSharedPtr<SWidget>& OldFocusedWidget, const FWidgetPath& NewFocusedWidgetPath, const TSharedPtr<SWidget>& NewFocusedWidget)
{
    // If focus has moved somewhere outside our subtree, any held hotkey is now stale, and its release may never reach us
    if (HeldHotkey == EKeys::Invalid && !PendingRename.Node.IsValid()) return;
    if (NewFocusedWidgetPath.ContainsWidget(this)) return;
    ForgetHeldHotkey(TEXT("focus left the graph"));
}

void SQuestlineGraphPanel::HandleApplicationActivationChanged(bool bIsActive)
{
    // Switching to another app leaves Slate's keyboard focus where it was, so HandleFocusChanging doesn't run, and a hotkey
    // released in the other app never reaches OnKeyUp
    if (bIsActive) return;
    if (HeldHotkey == EKeys::Invalid && !PendingRename.Node.IsValid()) return;
    ForgetHeldHotkey(TEXT("the editor lost the keyboard to another app"));
}

void SQuestlineGraphPanel::ForgetHeldHotkey(const TCHAR* Reason)
{
    if (HeldHotkey != EKeys::Invalid)
    {
        UE_LOG(LogSimpleQuest, Verbose, TEXT("Hotkey: %s while '%s' was held; a click no longer places a node."), Reason, *HeldHotkey.ToString());
    }
    if (UEdGraphNode* Node = PendingRename.Node.Get())
    {
        UE_LOG(LogSimpleQuest, Verbose, TEXT("Hotkey rename: %s before the key was released; '%s' keeps its title."), Reason, *Node->GetName());
    }
    HeldHotkey = EKeys::Invalid;
    PendingRename = FPendingHotkeyRename();
}

void SQuestlineGraphPanel::ProcessPendingRename()
{
    UEdGraphNode* Node = PendingRename.Node.Get();
    SGraphPanel* Panel = GraphEditor.IsValid() ? GraphEditor->GetGraphPanel() : nullptr;
    if (!Node || !Panel)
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

    // Graph-space viewport rect - derived from the panel's view offset, size, and zoom. Used to cull halos for nodes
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

        // Cull in graph space - skip nodes outside the current viewport. Paint-space geometry goes stale for culled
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
        // at the top of this method) - use it to position the halo exactly where the node was drawn.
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


/*-------------------------------------------*
 *          Mouse Events
 *-------------------------------------------*/

FReply SQuestlineGraphPanel::OnPreviewMouseButtonDown(const FGeometry& Geometry, const FPointerEvent& MouseEvent)
{
    if (HeldHotkey == EKeys::Invalid) return FReply::Unhandled();
    if (MouseEvent.GetEffectingButton() != EKeys::LeftMouseButton) return FReply::Unhandled();

    // A Shift-, Ctrl-, or Alt-click is a selection or a graph command, even with a placement key still held
    if (MouseEvent.GetModifierKeys().AnyModifiersDown()) return FReply::Unhandled();

    const FVector2D CursorGraphPos = ToGraphCoords(Geometry, MouseEvent.GetScreenSpacePosition());

    const FScopedTransaction Transaction(NSLOCTEXT("SimpleQuestEditor", "HotkeyPlaceNode", "Place Node (Hotkey)"));

    UEdGraphNode* NewNode = SpawnNodeForKey(HeldHotkey, CursorGraphPos + GetPinAlignmentOffset(HeldHotkey));

    // Once its widget exists, the node moves so its first input pin sits exactly under the cursor, as on the drag-from-pin path.
    // The offset above only gets it close: it can't know where a node without a title bar, such as AND, OR, or NOT, draws its
    // pins. A knot stays centered on the cursor.
    if (NewNode && !NewNode->IsA<UQuestlineNode_Knot>())
    {
        for (UEdGraphPin* Pin : NewNode->Pins)
        {
            if (Pin && Pin->Direction == EGPD_Input && !Pin->bHidden)
            {
                EnqueuePinAlignment(NewNode, Pin, CursorGraphPos);
                break;
            }
        }
    }

    UEdGraph* Graph = GraphEditor->GetCurrentGraph();
    if (Graph)
    {
        Graph->NotifyGraphChanged();
        if (UObject* Outer = Graph->GetOuter())
        {
            Outer->PostEditChange();
            Outer->MarkPackageDirty();
        }
    }
    return FReply::Handled();
}

/*-------------------------------------------*
 *          Pin-precise alignment
 *-------------------------------------------*/

void SQuestlineGraphPanel::EnqueuePinAlignment(UEdGraphNode* Node, UEdGraphPin* ConnectingPin, FVector2D TargetGraphPos)
{
    if (!Node || !ConnectingPin) return;
    FPendingPinAlignment Entry;
    Entry.Node = Node;
    Entry.ConnectingPinName = ConnectingPin->PinName;
    Entry.TargetGraphPos = TargetGraphPos;
    PendingAlignments.Add(MoveTemp(Entry));
}

void SQuestlineGraphPanel::ProcessPendingAlignments()
{
    if (!GraphEditor.IsValid()) { PendingAlignments.Empty(); return; }
    SGraphPanel* Panel = GraphEditor->GetGraphPanel();
    if (!Panel) { PendingAlignments.Empty(); return; }

    // Cap retries - if the widget isn't realized after this many ticks the spawn likely raced something else
    // (asset reload, editor close, etc.). Discard rather than hold forever.
    static constexpr int32 MaxAttempts = 5;

    for (int32 Idx = PendingAlignments.Num() - 1; Idx >= 0; --Idx)
    {
        FPendingPinAlignment& Entry = PendingAlignments[Idx];
        UEdGraphNode* Node = Entry.Node.Get();
        if (!Node) { PendingAlignments.RemoveAt(Idx); continue; }

        TSharedPtr<SGraphNode> NodeWidget = Panel->GetNodeWidgetFromGuid(Node->NodeGuid);
        const bool bWidgetReady = NodeWidget.IsValid() && !NodeWidget->GetDesiredSize().IsNearlyZero();
        if (!bWidgetReady)
        {
            if (++Entry.Attempts >= MaxAttempts) PendingAlignments.RemoveAt(Idx);
            continue;
        }

        UEdGraphPin* Pin = Node->FindPin(Entry.ConnectingPinName);
        TSharedPtr<SGraphPin> PinWidget = Pin ? NodeWidget->FindWidgetForPin(Pin) : nullptr;
        if (!PinWidget.IsValid() || PinWidget->GetTickSpaceGeometry().GetLocalSize().IsNearlyZero())
        {
            if (++Entry.Attempts >= MaxAttempts) PendingAlignments.RemoveAt(Idx);
            continue;
        }

        // Resolve the pin connector's current graph-space center, then shift the node by the delta so the pin lands
        // at TargetGraphPos. The pin connector is the small circular nub at the outer edge of the pin widget - left
        // edge for input pins, right edge for output pins - NOT the center of the whole pin+label widget. Aligning
        // to the widget center would offset by half the label width, which is the bug we're correcting from the
        // initial implementation.
        // Path: connector local pos → absolute pixels → panel-local → graph coords (via SNodePanel::PanelCoordToGraphCoord,
        // which folds in zoom + view offset). Avoids manual zoom math; matches the panel's own coordinate machinery.
        const FGeometry& PinGeom = PinWidget->GetTickSpaceGeometry();
        const FVector2D PinLocalSize = PinGeom.GetLocalSize();
        // FAppStyle's "Graph.Pin.Connected" / "Graph.Pin.Disconnected" brushes are 11×11 by default, so the
        // connector glyph's center sits ~5.5px in from the relevant edge. Hardcoded rather than queried because
        // the brush is style-managed and we don't have a SGraphPin API for "give me the connector center" exposed.
        static constexpr float ConnectorInset = 5.5f;
        const float ConnectorX = (Pin->Direction == EGPD_Input)
            ? ConnectorInset
            : PinLocalSize.X - ConnectorInset;
        const FVector2D PinConnectorLocal(ConnectorX, PinLocalSize.Y * 0.5f);
        const FVector2D PinAbsCenter = PinGeom.LocalToAbsolute(PinConnectorLocal);
        const FVector2D PinPanelLocal = Panel->GetTickSpaceGeometry().AbsoluteToLocal(PinAbsCenter);
        const FVector2D PinGraphPos = Panel->PanelCoordToGraphCoord(PinPanelLocal);

        const FVector2D Delta = Entry.TargetGraphPos - PinGraphPos;

        Node->Modify();
        Node->NodePosX += FMath::RoundToInt(Delta.X);
        Node->NodePosY += FMath::RoundToInt(Delta.Y);

        if (UEdGraph* Graph = Node->GetGraph())
        {
            Graph->NotifyGraphChanged();
        }

        UE_LOG(LogSimpleQuest, VeryVerbose, TEXT("PinAlignment: '%s' pin '%s' shifted by (%.1f, %.1f) → final pos (%d, %d)"),
            *Node->GetName(), *Entry.ConnectingPinName.ToString(), Delta.X, Delta.Y, Node->NodePosX, Node->NodePosY);

        PendingAlignments.RemoveAt(Idx);
    }
}

void SQuestlineGraphPanel::OnGraphAddedNodeNotify(const FEdGraphEditAction& EditAction)
{
    if (!(EditAction.Action & GRAPHACTION_AddNode)) return;

    // Drag-from-pin signal - set every frame by DrawPreviewConnector while the user drags, persists through drop.
    // Without this filter, programmatic AddNode calls (paste, schema-driven knot insertion in self-loops, etc.)
    // would be misclassified as drag-from-pin spawns. Cleared at the end of this handler so the next drag is
    // distinguishable from the previous one.
    UEdGraphPin* ActiveDragPin = UQuestlineGraphSchema::GetActiveDragFromPin();
    if (!ActiveDragPin) return;

    // Note: we do NOT capture cursor position here. By the time PerformAction completes (next Tick), the new node's
    // NodePosX/Y holds the drop location - same value passed as `Location` to FEdGraphSchemaAction_NewNode::Perform-
    // Action, which is where the wire-drag was released and the action menu opened. That's the anchor point we want.
    // Capturing cursor here would instead snapshot wherever the user clicked the menu *item*, which is unrelated to
    // the drop point and shifts every time the user picks a different menu position.

    for (const UEdGraphNode* AddedNode : EditAction.Nodes)
    {
        if (!AddedNode) continue;
        // Skip knots - UQuestlineGraphSchema::TryCreateConnection adds them at specific arch coordinates as part
        // of self-loop handling. Aligning their connector to cursor would override the schema's deliberate placement.
        // The action-menu "Add Reroute Node" path also creates knots, but for that case the default top-left-at-cursor
        // is close enough given the knot's small symmetric widget (16×16); pin-precise alignment isn't needed.
        if (AddedNode->IsA<UQuestlineNode_Knot>()) continue;

        FPendingConnectionPinLookup Entry;
        Entry.Node = const_cast<UEdGraphNode*>(AddedNode);
        PendingConnectionLookups.Add(MoveTemp(Entry));
    }

    // Consumed - reset so subsequent unrelated AddNode events don't inherit this drag's signal.
    UQuestlineGraphSchema::ClearActiveDragFromPin();
}

void SQuestlineGraphPanel::ProcessPendingConnectionLookups()
{
    // AutowireNewNode runs synchronously inside FEdGraphSchemaAction_NewNode::PerformAction, so by the time this
    // method runs at the next Tick, the connection either exists or never will. One attempt is enough; no retries.
    static constexpr int32 MaxAttempts = 1;

    for (int32 Idx = PendingConnectionLookups.Num() - 1; Idx >= 0; --Idx)
    {
        FPendingConnectionPinLookup& Entry = PendingConnectionLookups[Idx];
        UEdGraphNode* Node = Entry.Node.Get();
        if (!Node) { PendingConnectionLookups.RemoveAt(Idx); continue; }

        // Find the pin that AutowireNewNode connected - the one with a link to a pin on a different node.
        UEdGraphPin* ConnectingPin = nullptr;
        for (UEdGraphPin* Pin : Node->Pins)
        {
            if (!Pin) continue;
            for (UEdGraphPin* Linked : Pin->LinkedTo)
            {
                if (Linked && Linked->GetOwningNode() != Node)
                {
                    ConnectingPin = Pin;
                    break;
                }
            }
            if (ConnectingPin) break;
        }

        if (!ConnectingPin)
        {
            // AutowireNewNode found no acceptable candidate (rare - typically means the from-pin's category and
            // the new node's pins don't have any compatible pairing). Discard rather than retry; the connection
            // won't materialize spontaneously. Node stays at its initial drop position (existing behavior).
            if (++Entry.Attempts >= MaxAttempts) PendingConnectionLookups.RemoveAt(Idx);
            continue;
        }

        // Use the node's current NodePos as the alignment target. By the time PerformAction has completed (this
        // Tick runs after the action's synchronous run wraps), NodePosX/Y is the drop position the user released
        // the wire over - same value passed as `Location` to FEdGraphSchemaAction_NewNode::PerformAction. That's
        // "where we stopped dragging the wire", which is what designers expect the connector to land on, NOT the
        // current cursor position (which has moved to wherever the menu item was clicked).
        const FVector2D DropGraphPos(Node->NodePosX, Node->NodePosY);
        EnqueuePinAlignment(Node, ConnectingPin, DropGraphPos);
        PendingConnectionLookups.RemoveAt(Idx);
    }
}


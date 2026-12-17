// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "GraphEditor.h"
#include "Widgets/SCompoundWidget.h"
#include "GraphEditor.h"

class UEdGraph;

class SQuestlineGraphPanel : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SQuestlineGraphPanel) {}
		SLATE_ARGUMENT(SGraphEditor::FGraphEditorEvents, GraphEvents)
	SLATE_END_ARGS()

void Construct(const FArguments& InArgs, UEdGraph* InGraph, const TSharedPtr<FUICommandList>& InCommands);
	virtual ~SQuestlineGraphPanel() override;

	TSharedPtr<SGraphEditor> GetGraphEditor() const { return GraphEditor; }

	// SWidget interface
	virtual void Tick(const FGeometry& AllottedGeometry, const double InCurrentTime, const float InDeltaTime) override;
	virtual bool SupportsKeyboardFocus() const override { return false; }
	virtual FReply OnPreviewKeyDown(const FGeometry&, const FKeyEvent&) override;
	virtual FReply OnKeyUp(const FGeometry&, const FKeyEvent&) override;
	virtual FReply OnPreviewMouseButtonDown(const FGeometry&, const FPointerEvent&) override;

	/** Schedules a JumpToNode after the SGraphEditor's first render pass clears its initial ZoomToFit. */
	void JumpToNodeWhenReady(UEdGraphNode* Node);

	/**
	 * Sets the nodes to draw hover-highlight borders around on this panel's next paint. Replaces the previous set; pass an
	 * empty array to clear. Triggers a paint invalidation so the visual updates on the owning window's next tick - works
	 * across windows and monitors because each editor's panel paints on its own window independently.
	 */
	void SetHoverHighlightedNodes(const TArray<UEdGraphNode*>& Nodes);

	/** Convenience: clears the hover-highlight set. */
	void ClearHoverHighlight();

	/**
	 * True for a key that places a node while held: Q, W, E, R, X, A, S, or D, pressed with no modifier. With Shift, Ctrl, or Alt
	 * these keys belong to editor commands instead (Shift+W/A/S/D align, Ctrl+A selects all, Ctrl+S saves, Ctrl+D duplicates).
	 */
	static bool IsPlacementHotkey(const FKeyEvent& KeyEvent);

protected:
	virtual int32 OnPaint(const FPaintArgs& Args, const FGeometry& AllottedGeometry, const FSlateRect& MyCullingRect, FSlateWindowElementList& OutDrawElements, int32 LayerId, const FWidgetStyle& InWidgetStyle, bool bParentEnabled) const override;
	
private:
	TSet<TWeakObjectPtr<UEdGraphNode>> HoverHighlightedNodes;
	
	FVector2D ToGraphCoords(const FGeometry& Geometry, FVector2D ScreenPos) const;

	template<typename TNode>
	UEdGraphNode* SpawnNode(FVector2D GraphPos);

	UEdGraphNode* SpawnNodeForKey(FKey Key, FVector2D GraphPos);

	TSharedPtr<SGraphEditor> GraphEditor;

	// Key+click state (no drag): the placement key being held, noted in OnPreviewKeyDown and cleared in OnKeyUp
	FKey HeldHotkey = EKeys::Invalid;

	/**
	 * The renamable node a hotkey just placed. Its title opens for renaming only once that key is released, because while the
	 * key is held, key repeat would type its letter into the title. Only the last node placed in one hold is kept.
	 */
	struct FPendingHotkeyRename
	{
		TWeakObjectPtr<UEdGraphNode> Node;
		FKey Key = EKeys::Invalid;
		bool bKeyReleased = false;
		int32 Attempts = 0;
	};
	FPendingHotkeyRename PendingRename;
	void ProcessPendingRename();

	void HandleFocusChanging(const FFocusEvent& FocusEvent, const FWeakWidgetPath& OldFocusedWidgetPath, const TSharedPtr<SWidget>& OldFocusedWidget,
		const FWidgetPath& NewFocusedWidgetPath, const TSharedPtr<SWidget>& NewFocusedWidget);
	void HandleApplicationActivationChanged(bool bIsActive);

	/** Treats a held hotkey as released and drops its pending rename, for when the key's release can no longer reach this panel. */
	void ForgetHeldHotkey(const TCHAR* Reason);

	UEdGraphNode* PendingJumpNode = nullptr;
	bool bHasTicked = false;

	/**
	 * Pending pin-alignment entry - captures a freshly-spawned hotkey node and the graph-space position one of its pins should
	 * land at: the connecting pin on the drag-from-pin path, the first input pin on the key+click path. Processed in Tick once
	 * the node's Slate widget is realized (queried via SGraphPanel::GetNodeWidgetFromGuid + SGraphNode::FindWidgetForPin).
	 * Mirrors JumpToNodeWhenReady's tick-deferred pattern. Corrects the GetPinAlignmentOffset estimate, which can't know where
	 * a node without a title bar draws its pins.
	 */
	struct FPendingPinAlignment
	{
		TWeakObjectPtr<UEdGraphNode> Node;
		FName ConnectingPinName;
		FVector2D TargetGraphPos = FVector2D::ZeroVector;
		int32 Attempts = 0;
	};
	TArray<FPendingPinAlignment> PendingAlignments;
	void ProcessPendingAlignments();
	void EnqueuePinAlignment(UEdGraphNode* Node, UEdGraphPin* ConnectingPin, FVector2D TargetGraphPos);

	/**
	 * First-stage queue for the right-click action-menu drag-from-pin path. UEdGraph::OnGraphChanged fires Add events
	 * synchronously inside FEdGraphSchemaAction_NewNode::PerformAction - at that moment AutowireNewNode hasn't yet run,
	 * so we can't identify the connecting pin directly. Capture the node + cursor position now, and resolve the connecting
	 * pin at the next Tick (post-PerformAction). The resolved alignment is then handed off to PendingAlignments above.
	 */
	struct FPendingConnectionPinLookup
	{
		TWeakObjectPtr<UEdGraphNode> Node;
		int32 Attempts = 0;
	};
	TArray<FPendingConnectionPinLookup> PendingConnectionLookups;

	TWeakObjectPtr<UEdGraph> SubscribedGraph;
	FDelegateHandle GraphChangedDelegateHandle;

	void OnGraphAddedNodeNotify(const FEdGraphEditAction& EditAction);
	void ProcessPendingConnectionLookups();
};


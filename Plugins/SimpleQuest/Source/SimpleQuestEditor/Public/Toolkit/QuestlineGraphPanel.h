// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "GraphEditor.h"
#include "SGraphPin.h"
#include "Widgets/SCompoundWidget.h"

class UEdGraph;
class FQuestGraphEditing;

class SIMPLEQUESTEDITOR_API SQuestlineGraphPanel : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SQuestlineGraphPanel) {}
		SLATE_ARGUMENT(SGraphEditor::FGraphEditorEvents, GraphEvents)
		SLATE_ARGUMENT(TWeakPtr<FAssetEditorToolkit>, AssetEditorToolkit)
		SLATE_EVENT(FSimpleDelegate, OnNavigateHistoryBack)
		SLATE_EVENT(FSimpleDelegate, OnNavigateHistoryForward)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs, UEdGraph* InGraph, const TSharedPtr<FUICommandList>& InCommands);

	TSharedPtr<SGraphEditor> GetGraphEditor() const { return GraphEditor; }

	// SWidget interface
	virtual void Tick(const FGeometry& AllottedGeometry, const double InCurrentTime, const float InDeltaTime) override;
	virtual bool SupportsKeyboardFocus() const override { return false; }
	/** Schedules a JumpToNode after the SGraphEditor's first render pass clears its initial ZoomToFit. */
	void JumpToNodeWhenReady(UEdGraphNode* Node);

	/**
	 * Sets the nodes to draw hover-highlight borders around on this panel's next paint. Replaces the previous set; pass an
	 * empty array to clear. Triggers a paint invalidation so the visual updates on the owning window's next tick — works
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

	virtual FReply OnKeyUp(const FGeometry&, const FKeyEvent&) override;
	virtual FReply OnPreviewKeyDown(const FGeometry& Geometry, const FKeyEvent& Event) override;

protected:
	virtual int32 OnPaint(const FPaintArgs& Args, const FGeometry& AllottedGeometry, const FSlateRect& MyCullingRect, FSlateWindowElementList& OutDrawElements, int32 LayerId, const FWidgetStyle& InWidgetStyle, bool bParentEnabled) const override;
	
private:
	TSet<TWeakObjectPtr<UEdGraphNode>> HoverHighlightedNodes;

	decltype(SGraphEditor::FGraphEditorEvents::OnSpawnNodeByShortcutAtLocation) AuthorShortcut;
	FReply SpawnByShortcut(FInputChord Chord, const FVector2f& Position);
	TSharedPtr<SGraphEditor> GraphEditor;
	TSharedPtr<FUICommandList> ViewCommands;
	TSharedPtr<FQuestGraphEditing> Editing;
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

	// Only a plain key + click needs an anchor. SGraphPanel handles the wire drag.
	struct FPendingPinAlignment
	{
		FGraphPinHandle Pin;
		FVector2f Target;
		int32 Attempts = 0;
	};
	TArray<FPendingPinAlignment> PendingAlignments;
	void ProcessPendingAlignments();

	TWeakObjectPtr<UEdGraphNode> PendingJumpNode;
	bool bHasTicked = false;
};


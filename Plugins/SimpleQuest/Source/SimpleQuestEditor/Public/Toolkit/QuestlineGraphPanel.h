// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "GraphEditor.h"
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
	TWeakObjectPtr<UEdGraphNode> PendingJumpNode;
	bool bHasTicked = false;
};


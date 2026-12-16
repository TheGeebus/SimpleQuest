// SPDX-License-Identifier: MIT
#pragma once

#include "GraphEditor.h"

class UToolMenu;
class UGraphNodeContextMenuContext;
class UQuestlineGraph;

/** Per-view adapter for native editor commands. Node classes supply capabilities through UEdGraphNode. */
class FQuestGraphEditing : public TSharedFromThis<FQuestGraphEditing>
{
public:
	FQuestGraphEditing(TSharedRef<SGraphEditor> InView, FSingleNodeEvent InNavigate) : View(InView), Navigate(MoveTemp(InNavigate)) {}
	void Bind(const TSharedRef<FUICommandList>& Commands);
	static void PopulateMenu(UToolMenu* Menu, const UGraphNodeContextMenuContext& Context);
	static void RemapDuplicatedAsset(UQuestlineGraph& Asset);

private:
	enum class EOperation { Copy, Cut, Delete };
	FGraphPanelSelectionSet Eligible(EOperation Operation) const;
	bool CanEdit() const;
	bool CanUseSelection(EOperation Operation) const;
	static FString CopySelection(const FGraphPanelSelectionSet& Nodes);
	void CopyOrRemove(EOperation Operation);
	bool CanPaste() const;
	void Paste();
	void PasteNodesFromText(const FString& Text, const FText& TransactionDescription);
	void Duplicate();
	bool CanRename() const;
	void Rename();
	void CreateComment();
	const TSharedRef<SGraphEditor> View;
	const FSingleNodeEvent Navigate;
};

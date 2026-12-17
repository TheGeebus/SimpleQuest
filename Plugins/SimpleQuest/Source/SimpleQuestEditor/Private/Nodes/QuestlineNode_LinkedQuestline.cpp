// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Nodes/QuestlineNode_LinkedQuestline.h"

#include "Quests/QuestlineGraph.h"
#include "Utilities/SimpleQuestEditorUtils.h"
#include "Editor.h"
#include "SimpleQuestLog.h"
#include "Subsystems/AssetEditorSubsystem.h"

#define LOCTEXT_NAMESPACE "SimpleQuestEditor"

FText UQuestlineNode_LinkedQuestline::GetNodeTitle(ENodeTitleType::Type TitleType) const
{
	// Palette / menu contexts show the type label only - no instance exists yet.
	if (TitleType == ENodeTitleType::MenuTitle || TitleType == ENodeTitleType::ListView)
	{
		return LOCTEXT("LinkedQuestlineMenuTitle", "Linked Questline");
	}

	// Placed / editable contexts show NodeLabel - the designer-authored identity that drives the compiled tag segment
	// (SimpleQuest.Questline.<ParentID>.<NodeLabel>). Same convention as Step and Quest. The linked asset reference is
	// displayed prominently in the inline picker widget on the node body, so no redundant header decoration.
	return NodeLabel;
}

FLinearColor UQuestlineNode_LinkedQuestline::GetNodeTitleColor() const
{
	return SQ_ED_NODE_LINKED;
}

void UQuestlineNode_LinkedQuestline::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	Super::PostEditChangeProperty(PropertyChangedEvent);
	if (PropertyChangedEvent.GetPropertyName() == GET_MEMBER_NAME_CHECKED(UQuestlineNode_LinkedQuestline, LinkedGraph))
	{
		RebuildOutcomePinsFromLinkedGraph();
	}
}

void UQuestlineNode_LinkedQuestline::PostLoad()
{
	Super::PostLoad();
	RebuildOutcomePinsFromLinkedGraph();
}

bool UQuestlineNode_LinkedQuestline::CanJumpToDefinition() const
{
	return !LinkedGraph.IsNull();
}

void UQuestlineNode_LinkedQuestline::JumpToDefinition() const
{
	if (!GEditor) return;

	UQuestlineGraph* Linked = LinkedGraph.LoadSynchronous();
	if (!Linked)
	{
		UE_LOG(LogSimpleQuest, Warning, TEXT("Go To Definition: '%s' could not load its linked questline '%s'."), *GetName(), *LinkedGraph.ToString());
		return;
	}
	UE_LOG(LogSimpleQuest, Verbose, TEXT("Go To Definition: '%s' opened its linked questline '%s'."), *GetName(), *Linked->GetName());
	GEditor->GetEditorSubsystem<UAssetEditorSubsystem>()->OpenEditorForAsset(Linked);
}

TArray<FName> UQuestlineNode_LinkedQuestline::CollectLinkedOutcomes() const
{
	UEdGraph* Graph = nullptr;
	if (!LinkedGraph.IsNull())
	{
		if (UQuestlineGraph* LoadedGraph = LinkedGraph.LoadSynchronous())
		{
			Graph = LoadedGraph->QuestlineEdGraph;
		}
	}

	TArray<FName> DesiredOutcomes = FSimpleQuestEditorUtilities::CollectExitOutcomeTagNames(Graph);
	FSimpleQuestEditorUtilities::SortPinNamesAlphabetical(DesiredOutcomes);
	return DesiredOutcomes;
}

void UQuestlineNode_LinkedQuestline::AllocateOutcomePins()
{
	for (const FName Outcome : CollectLinkedOutcomes()) CreatePin(EGPD_Output, TEXT("QuestOutcome"), Outcome);
}

void UQuestlineNode_LinkedQuestline::RebuildOutcomePinsFromLinkedGraph()
{
	SyncPinsByCategory(EGPD_Output, TEXT("QuestOutcome"), CollectLinkedOutcomes(), { TEXT("QuestDeactivate"), TEXT("QuestDeactivated") });
}


#undef LOCTEXT_NAMESPACE
